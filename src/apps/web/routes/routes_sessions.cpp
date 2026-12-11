// routes_sessions.cpp — Route registrations extracted from server.cpp
#include "web/server_impl.hpp"
#include "session/session_load_metrics.hpp"
#include "session/session_file_reader.hpp"
#include "web/handlers/session_history_handler.hpp"
#include "web/session_reference_context.hpp"
#include "web/trajectory_legacy_projection.hpp"
#include "session/compact_checkpoint.hpp"
#include "session/detail_panel_context.hpp"
#include "session/composer_content.hpp"
#include "session/fork_attachment_context.hpp"
#include "session/pasted_text_attachment.hpp"
#include "session/global_session_catalog.hpp"
#include "session/session_rewind.hpp"
#include "session/session_trajectory.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

namespace acecode::web {

using nlohmann::json;

namespace {

// Crow 的 url_params.get() 返回值已经过一次 qs_decode('+'→空格、%xx 解码),
// 这里绝不能再 decode 一遍:查询里的字面 '+' / '%'(如 "C++")会被二次解码破坏。
std::string trim_query_param(const char* raw) {
    if (!raw) return {};
    std::string value(raw);
    std::size_t first = 0;
    while (first < value.size() &&
           std::isspace(static_cast<unsigned char>(value[first])) != 0) {
        ++first;
    }
    std::size_t last = value.size();
    while (last > first &&
           std::isspace(static_cast<unsigned char>(value[last - 1])) != 0) {
        --last;
    }
    return value.substr(first, last - first);
}

int parse_search_limit(const char* raw) {
    if (!raw || !*raw) return 50;
    try {
        int value = std::stoi(raw);
        if (value < 1) return 1;
        if (value > 100) return 100;
        return value;
    } catch (...) {
        return 50;
    }
}

bool valid_search_request_id(const std::string& value) {
    if (value.empty()) return true; // Legacy clients cannot explicitly cancel.
    if (value.size() > 128) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.';
    });
}

json global_search_entry_to_json(const GlobalSessionCatalogEntry& entry) {
    const auto& meta = entry.meta;
    WorktreeSessionInfo worktree = meta.worktree;
    if (entry.active) {
        worktree.worktree_path = entry.active->worktree_path;
        worktree.worktree_name = entry.active->worktree_name;
        worktree.worktree_branch = entry.active->worktree_branch;
    }
    const auto title = entry.active && !entry.active->title.empty()
        ? entry.active->title
        : meta.title;
    const auto updated_at = entry.active && !entry.active->updated_at.empty()
        ? entry.active->updated_at
        : meta.updated_at;
    json item{
        {"id", meta.id},
        {"title", title},
        {"title_source", meta.title_source},
        {"summary", meta.summary},
        {"created_at", meta.created_at},
        {"updated_at", updated_at},
        {"cwd", meta.no_workspace ? std::string{} : meta.cwd},
        {"working_cwd", worktree.active() ? worktree.worktree_path : meta.cwd},
        {"workspace_hash", meta.no_workspace ? std::string{} : entry.workspace_hash},
        {"workspaceName", meta.no_workspace
            ? std::string{"\u65e0\u5de5\u4f5c\u533a"}
            : entry.workspace_name},
        {"workspace_cwd", meta.no_workspace
            ? std::string{}
            : entry.workspace_cwd},
        {"workspace_visible", entry.workspace_visible},
        {"no_workspace", meta.no_workspace},
        {"active", entry.active.has_value()},
        {"busy", entry.active ? entry.active->busy : false},
    };
    if (worktree.active()) {
        item["worktree"] = {
            {"name", worktree.worktree_name},
            {"branch", worktree.worktree_branch},
            {"path", worktree.worktree_path},
        };
    }
    if (entry.content_match) {
        item["search_match"] = json{
            {"kind", "user_message"},
            {"score", entry.content_match->score},
            {"message_ordinal", entry.content_match->message_ordinal},
            {"message_position", std::to_string(entry.content_match->message_position)},
            {"snippet", entry.content_match->snippet},
            {"attachments", entry.content_match->matched_attachment_names},
        };
    }
    return item;
}

json global_search_errors_to_json(
    const std::vector<GlobalSessionCatalogError>& errors) {
    json result = json::array();
    for (const auto& error : errors) {
        result.push_back(json{
            {"hash", error.workspace_hash},
            {"project_dir", error.project_dir},
            {"stage", error.stage},
            {"message", error.message},
        });
    }
    return result;
}

json global_search_progress_to_json(const GlobalSessionCatalogProgress& progress) {
    return json{
        {"scanned_projects", progress.scanned_projects},
        {"total_projects", progress.total_projects},
        {"generation", progress.generation},
        {"complete", progress.complete},
        {"paused", progress.paused},
    };
}

std::optional<std::string> verified_attachment_source_path(
    const std::string& raw,
    std::string& error) {
    if (raw.empty()) return std::nullopt;
    if (raw.size() > 32768) {
        error = "attachment source path is too long";
        return std::nullopt;
    }

    const std::filesystem::path input = path_from_utf8(raw);
    if (!input.is_absolute()) {
        error = "attachment source path must be absolute";
        return std::nullopt;
    }

    std::error_code ec;
    const std::filesystem::path canonical =
        std::filesystem::weakly_canonical(input, ec);
    if (ec || canonical.empty() ||
        !std::filesystem::is_regular_file(canonical, ec) || ec) {
        error = "attachment source path is unavailable";
        return std::nullopt;
    }
    return path_to_utf8_generic(canonical);
}

std::optional<std::string> attachment_source_path(
    const AttachmentRecord& record) {
    if (!record.metadata.is_object()) return std::nullopt;
    const auto it = record.metadata.find("source_path");
    if (it == record.metadata.end() || !it->is_string()) return std::nullopt;
    const std::string path = it->get<std::string>();
    return path.empty() ? std::nullopt : std::optional<std::string>{path};
}

std::string attachment_source_context(const AttachmentRecord& record,
                                      const std::string& source_path) {
    return "[Local attachment source]\n" + json{
        {"name", record.name},
        {"absolute_path", source_path},
    }.dump(2);
}

} // namespace

ParsedSessionUserInputRequest
WebServer::Impl::parse_session_user_input_request(
    const std::string& body,
    const std::string& session_id,
    bool allow_worktree,
    bool force_detail_panel) {
    ParsedSessionUserInputRequest result;
    std::string text;
    std::string client_message_id;
    json attachment_refs = json::array();
    json contexts = json::array();
    json composer_content;
    std::string composer_text;
    bool leads_with_pasted_text = false;
    std::vector<SessionReferenceDescriptor> session_references;
    std::optional<json> detail_panel_snapshot;

    try {
        auto payload = json::parse(body);
        if (!payload.is_object()) {
            result.error = "request body must be an object";
            return result;
        }
        if (payload.contains("text") && payload["text"].is_string()) {
            text = payload["text"].get<std::string>();
        }
        if (payload.contains("attachments") &&
            payload["attachments"].is_array()) {
            attachment_refs = payload["attachments"];
        }
        if (payload.contains("contexts") && payload["contexts"].is_array()) {
            contexts = payload["contexts"];
        }
        // 详情面板快照单独一个字段:放进 contexts 会关掉 /技能 展开。
        if (payload.contains(detail_panel::kMetadataKey)) {
            detail_panel_snapshot =
                detail_panel::sanitize_snapshot(payload[detail_panel::kMetadataKey]);
        }
        if (payload.contains("session_references")) {
            auto parsed_references = parse_session_reference_descriptors(
                payload["session_references"]);
            if (!parsed_references.ok) {
                result.error = std::move(parsed_references.error);
                return result;
            }
            session_references = std::move(parsed_references.references);
        }
        if (payload.contains("composer_content")) {
            auto normalized = normalize_composer_content(payload["composer_content"]);
            if (!normalized.ok) {
                result.error = normalized.error;
                return result;
            }
            composer_content = std::move(normalized.content);
            // The message body is the submission text: editor pieces plus
            // inline pasted blocks. normalized.text (editor text only) is
            // for drafts and restore, never the body.
            composer_text = std::move(normalized.submission_text);
            leads_with_pasted_text = normalized.leads_with_pasted_text;
            // Session-reference tokens have a separately normalized display
            // string. Preserve that compatibility projection when supplied.
            if (session_references.empty() || !payload.contains("text")) text = composer_text;
        }
        if (payload.contains("swarm_mode") && !payload["swarm_mode"].is_null()) {
            const auto& value = payload["swarm_mode"];
            if (value.is_boolean()) {
                result.swarm_mode = value.get<bool>() ? SwarmMode::Star : SwarmMode::Off;
            } else if (value.is_string() &&
                       (value == "star" || value == "mesh" || value == "off")) {
                result.swarm_mode = parse_swarm_mode(value.get<std::string>());
            } else {
                result.error = R"(swarm_mode must be "star", "mesh" or false)";
                return result;
            }
        }
        if (payload.contains("client_message_id") &&
            payload["client_message_id"].is_string()) {
            const auto candidate =
                payload["client_message_id"].get<std::string>();
            if (!candidate.empty() && candidate.size() <= 256) {
                client_message_id = candidate;
            }
        }
        if (payload.contains("expected_turn_id") &&
            payload["expected_turn_id"].is_string()) {
            result.expected_turn_id =
                payload["expected_turn_id"].get<std::string>();
        }
        if (payload.contains("request_id") &&
            payload["request_id"].is_string()) {
            result.question_request_id =
                payload["request_id"].get<std::string>();
        }
        if (payload.contains("worktree") &&
            payload["worktree"].is_object()) {
            const auto& worktree = payload["worktree"];
            if (worktree.contains("create") &&
                worktree["create"].is_boolean()) {
                result.worktree_create = worktree["create"].get<bool>();
            }
            if (worktree.contains("base") &&
                worktree["base"].is_string()) {
                result.worktree_base = worktree["base"].get<std::string>();
            }
        }
    } catch (const std::exception& e) {
        result.error = std::string("bad json: ") + e.what();
        return result;
    }

    if (result.worktree_create && !allow_worktree) {
        result.error = "worktree creation is not allowed for turn steering";
        return result;
    }
    if (text.empty() && attachment_refs.empty() && contexts.empty() &&
        session_references.empty()) {
        result.error = "text or attachment required";
        return result;
    }

    // Worktree intent belongs to the ordinary first-message transaction and
    // must apply before command expansion or attachment lookup so all later
    // resolution observes the final session cwd.
    if (result.worktree_create) {
        if (!deps.session_registry) {
            result.status = 503;
            result.error = "session registry unavailable";
            return result;
        }
        auto worktree = deps.session_registry->enter_worktree_for_web(
            session_id, result.worktree_base);
        if (!worktree.ok) {
            result.status = worktree.http_status;
            result.error = worktree.error;
            return result;
        }
        result.worktree_path = worktree.worktree_path;
        result.worktree_name = "ses-" + session_id;
        result.worktree_branch = worktree.worktree_branch;
    }

    std::string original_text = text;
    bool expanded = false;
    SelectionPromptContext selection_context =
        build_selection_prompt_context(contexts);
    const bool selection_expanded = !selection_context.prompt.empty();
    PageAnnotationPromptContext page_annotation_context =
        build_page_annotation_prompt_context(contexts);
    const bool page_annotations_expanded =
        !page_annotation_context.prompt.empty();

    std::vector<ResolvedSessionReference> resolved_references;
    resolved_references.reserve(session_references.size());
    for (const auto& reference : session_references) {
        if (reference.session_id == session_id) {
            result.error = "cannot reference the current session";
            return result;
        }

        ResolvedSessionReference resolved;
        resolved.descriptor = reference;
        bool found = false;

        if (deps.session_registry) {
            if (auto entry = deps.session_registry->acquire(
                    reference.session_id)) {
                const std::string actual_workspace_hash = entry->no_workspace
                    ? std::string{}
                    : (!entry->workspace_hash.empty()
                        ? entry->workspace_hash
                        : SessionStorage::compute_project_hash(entry->cwd));
                if (entry->no_workspace != reference.no_workspace ||
                    (!reference.no_workspace &&
                     actual_workspace_hash != reference.workspace_hash)) {
                    result.error = "referenced session scope mismatch";
                    return result;
                }

                if (entry->sm) {
                    resolved.messages = entry->sm->load_active_messages();
                    const std::string title = entry->sm->current_title();
                    if (!title.empty()) resolved.descriptor.title = title;
                }
                if (reference.no_workspace) {
                    if (resolved.descriptor.workspace_name.empty()) {
                        resolved.descriptor.workspace_name = "Task";
                    }
                } else if (auto workspace =
                               resolve_workspace(actual_workspace_hash)) {
                    resolved.descriptor.workspace_hash = workspace->hash;
                    resolved.descriptor.workspace_name = workspace->name.empty()
                        ? acecode::desktop::default_workspace_name(workspace->cwd)
                        : workspace->name;
                } else if (resolved.descriptor.workspace_name.empty()) {
                    resolved.descriptor.workspace_name =
                        acecode::desktop::default_workspace_name(entry->cwd);
                }
                found = true;
            }
        }

        if (!found && reference.no_workspace) {
            if (auto meta = find_no_workspace_session_meta(
                    reference.session_id)) {
                if (!meta->no_workspace || meta->cwd.empty()) {
                    result.error = "referenced session scope mismatch";
                    return result;
                }
                const auto candidates = SessionStorage::find_session_files(
                    SessionStorage::get_project_dir(meta->cwd),
                    reference.session_id);
                if (!candidates.empty()) {
                    resolved.messages = SessionStorage::load_messages(
                        candidates.front().jsonl_path);
                    if (!meta->title.empty()) {
                        resolved.descriptor.title = meta->title;
                    }
                    if (resolved.descriptor.workspace_name.empty()) {
                        resolved.descriptor.workspace_name = "Task";
                    }
                    found = true;
                }
            }
        }

        if (!found && !reference.no_workspace) {
            if (auto workspace = resolve_workspace(reference.workspace_hash)) {
                const auto candidates = SessionStorage::find_session_files(
                    workspace_project_dir(*workspace),
                    reference.session_id);
                if (!candidates.empty()) {
                    resolved.messages = SessionStorage::load_messages(
                        candidates.front().jsonl_path);
                    const auto meta = SessionStorage::read_meta(
                        candidates.front().meta_path);
                    if (!meta.id.empty() && meta.no_workspace) {
                        result.error = "referenced session scope mismatch";
                        return result;
                    }
                    if (!meta.title.empty()) {
                        resolved.descriptor.title = meta.title;
                    }
                    resolved.descriptor.workspace_hash = workspace->hash;
                    resolved.descriptor.workspace_name = workspace->name.empty()
                        ? acecode::desktop::default_workspace_name(workspace->cwd)
                        : workspace->name;
                    found = true;
                }
            }
        }

        if (!found) {
            result.status = 404;
            result.error = "referenced session not found";
            return result;
        }
        resolved_references.push_back(std::move(resolved));
    }
    const auto session_reference_context =
        build_session_reference_prompt_context(resolved_references);
    const bool session_references_expanded =
        !session_reference_context.prompt.empty();

    // Attachments normally keep a slash command literal (the files are extra
    // input the command does not know about). Pasted-text attachments are the
    // exception: they are the user's own material that the composer moved into
    // a file only because it is large, so "/<skill> analyse this" must expand
    // the same way whether the pasted log stayed inline or became a file.
    // Judged from the stored records, never from client-side markers. A
    // lookup failure here is not reported: the attachment loop below returns
    // the proper 404.
    bool only_pasted_text_attachments = false;
    if (!attachment_refs.empty() && contexts.empty() && !leads_with_pasted_text &&
        deps.session_registry) {
        if (auto entry = deps.session_registry->acquire(session_id)) {
            const std::string project_dir = SessionStorage::get_project_dir(entry->cwd);
            only_pasted_text_attachments = true;
            for (const auto& ref : attachment_refs) {
                std::string attachment_id;
                if (ref.is_string()) {
                    attachment_id = ref.get<std::string>();
                } else if (ref.is_object() && ref.contains("id") && ref["id"].is_string()) {
                    attachment_id = ref["id"].get<std::string>();
                }
                const auto record = attachment_id.empty()
                    ? std::nullopt
                    : load_attachment(project_dir, session_id, attachment_id);
                if (!record || !is_pasted_text_attachment(*record)) {
                    only_pasted_text_attachments = false;
                    break;
                }
            }
        }
    }
    const bool attachments_allow_expansion =
        attachment_refs.empty() || only_pasted_text_attachments;

    // A message whose first piece is a pasted block is pasted material, not a
    // typed command: pasting a log that starts with "/<skill>" must not expand.
    if (attachments_allow_expansion && contexts.empty() && !leads_with_pasted_text &&
        deps.session_registry && deps.app_config) {
        if (auto entry = deps.session_registry->acquire(session_id)) {
            if (!entry->cwd.empty()) {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                auto command = web::try_expand_opencode_command(
                    text, *deps.app_config, entry->cwd);
                if (command.expanded) {
                    text = std::move(command.text);
                    expanded = true;
                }
            }
        }
    }
    if (!expanded && attachments_allow_expansion && contexts.empty() &&
        !leads_with_pasted_text && deps.session_registry) {
        if (auto skills =
                deps.session_registry->skill_registry_snapshot(session_id)) {
            auto skill = web::try_expand_skill_command(text, *skills);
            if (skill.expanded) {
                text = std::move(skill.text);
                expanded = true;
            }
        }
    }
    if (selection_expanded || page_annotations_expanded) {
        std::string quoted_context;
        if (selection_expanded) {
            quoted_context += selection_context.prompt;
        }
        if (page_annotations_expanded) {
            quoted_context += page_annotation_context.prompt;
        }
        text = build_quoted_context_augmented_prompt(
            quoted_context, original_text);
    }
    if (session_references_expanded) {
        text = build_session_reference_augmented_prompt(
            session_reference_context, text);
    }

    // 详情面板:快照随消息记下(detail_panel_read 工具读它);「用户看得到的页签」和模型
    // 上次知道的不一样时,才在正文末尾加一行(detail_panel_context.hpp)。没打字的消息
    // 不加,否则这一行会被当成用户说的话显示出来;下一条再说。
    json detail_panel_meta;
    bool detail_panel_announced = false;
    if (detail_panel_snapshot && deps.session_registry) {
        if (auto entry = deps.session_registry->acquire(session_id); entry && entry->sm) {
            const auto state = entry->sm->detail_panel_state();
            const std::string brief =
                detail_panel::brief(*detail_panel_snapshot, entry->cwd);
            const std::string line = has_non_whitespace(original_text)
                ? detail_panel::announcement_for(
                      brief, state.announced, force_detail_panel)
                : std::string{};
            if (!line.empty()) {
                text += "\n\n" + line;
                detail_panel_announced = true;
            }
            detail_panel_meta = detail_panel::message_metadata(
                *detail_panel_snapshot, brief, detail_panel_announced);
        }
    }

    result.input.text = text;
    if (expanded || selection_expanded || page_annotations_expanded ||
        session_references_expanded || detail_panel_announced) {
        result.input.display_text = original_text;
    }
    if (!detail_panel_meta.is_null()) {
        result.input.metadata[detail_panel::kMetadataKey] =
            std::move(detail_panel_meta);
    }
    if (!client_message_id.empty()) {
        result.input.metadata["client_message_id"] = client_message_id;
    }
    if (result.swarm_mode) {
        result.input.metadata["swarm_mode"] = swarm_mode_name(*result.swarm_mode);
    }
    json verified_attachment_records = json::array();
    if (session_references_expanded) {
        result.input.metadata["session_references"] =
            session_reference_context.meta;
        result.input.metadata["display_text"] = original_text;
    }

    if (!attachment_refs.empty() || !contexts.empty()) {
        if (!deps.session_registry) {
            result.status = 503;
            result.error = "session registry unavailable";
            return result;
        }
        auto entry = deps.session_registry->acquire(session_id);
        if (!entry) {
            result.status = 404;
            result.error = "unknown session";
            return result;
        }

        json parts = json::array();
        if (!text.empty()) {
            parts.push_back(json{{"type", "text"}, {"text", text}});
        }

        json attachment_meta = json::array();
        const std::string project_dir =
            SessionStorage::get_project_dir(entry->cwd);
        for (const auto& ref : attachment_refs) {
            std::string attachment_id;
            if (ref.is_string()) {
                attachment_id = ref.get<std::string>();
            } else if (ref.is_object() && ref.contains("id") &&
                       ref["id"].is_string()) {
                attachment_id = ref["id"].get<std::string>();
            }
            if (attachment_id.empty()) {
                result.error = "attachment id required";
                return result;
            }

            std::string error;
            auto record =
                load_attachment(project_dir, session_id, attachment_id, &error);
            if (!record.has_value()) {
                result.status = 404;
                result.error =
                    error.empty() ? "attachment not found" : error;
                return result;
            }

            json metadata = attachment_to_json(*record);
            attachment_meta.push_back(metadata);
            verified_attachment_records.push_back(metadata);
            if (auto source_path = attachment_source_path(*record)) {
                parts.push_back(json{
                    {"type", "text"},
                    {"text", attachment_source_context(*record, *source_path)},
                });
            }
            const std::string part_kind = attachment_kind_for_mime(
                record->mime_type, record->name);
            parts.push_back(json{
                {"type", part_kind == "image" ? "image" : "file"},
                {"attachment", std::move(metadata)},
            });
        }

        json context_meta = json::array();
        bool page_annotations_recorded = false;
        for (const auto& context : contexts) {
            if (!context.is_object()) continue;
            if (json_string_field(context, "type") == "selection") {
                auto metadata = sanitized_selection_context_meta(context);
                if (!metadata.has_value()) continue;
                context_meta.push_back(*metadata);
                parts.push_back(json{
                    {"type", "selection_context"},
                    {"context", *metadata},
                });
            } else if (json_string_field(context, "type") ==
                       "page_annotations") {
                if (page_annotations_recorded ||
                    page_annotation_context.meta.empty()) {
                    continue;
                }
                page_annotations_recorded = true;
                const json metadata = page_annotation_context.meta[0];
                context_meta.push_back(metadata);
                parts.push_back(json{
                    {"type", "page_annotations_context"},
                    {"context", metadata},
                });
            } else {
                context_meta.push_back(context);
                parts.push_back(json{
                    {"type", "browser_context"},
                    {"context", context},
                });
            }
        }

        result.input.content_parts = std::move(parts);
        if (!result.input.metadata.is_object()) {
            result.input.metadata = json::object();
        }
        if (!attachment_meta.empty()) {
            result.input.metadata["attachments"] =
                std::move(attachment_meta);
        }
        if (!context_meta.empty()) {
            result.input.metadata["contexts"] = std::move(context_meta);
        }
        if (selection_expanded) {
            result.input.metadata["selection_context_expanded"] = true;
            result.input.metadata["display_text"] = original_text;
        }
        if (page_annotations_expanded) {
            result.input.metadata["page_annotations_expanded"] = true;
            result.input.metadata["display_text"] = original_text;
        }
    }

    if (!composer_content.is_null()) {
        if (!resolve_composer_content_attachments(
                composer_content, verified_attachment_records, result.error)) return result;
        result.input.metadata["composer_content"] = std::move(composer_content);
    }
    result.ok = true;
    result.status = 200;
    return result;
}

crow::response WebServer::Impl::handle_turn_input_request(
    const crow::request& req,
    const std::string& session_id,
    bool interrupting) {
    if (auto rejection = require_auth(req)) {
        return std::move(*rejection);
    }
    if (!deps.session_client) {
        crow::response response(503);
        response.body = json{
            {"error", "SESSION_CLIENT_UNAVAILABLE"},
            {"message", "session client unavailable"},
        }.dump();
        response.add_header("Content-Type", "application/json");
        return with_cors(req, std::move(response));
    }

    auto parsed = parse_session_user_input_request(
        req.body, session_id, /*allow_worktree=*/false);
    if (!parsed.ok) {
        crow::response response(parsed.status);
        const bool unknown_session =
            parsed.status == 404 && parsed.error == "unknown session";
        response.body = json{
            {"error", unknown_session
                ? "UNKNOWN_SESSION"
                : "INVALID_TURN_INPUT"},
            {"message", parsed.error},
        }.dump();
        response.add_header("Content-Type", "application/json");
        return with_cors(req, std::move(response));
    }
    if (parsed.expected_turn_id.empty()) {
        crow::response response(400);
        response.body = json{
            {"error", "EXPECTED_TURN_ID_REQUIRED"},
            {"message", "expected_turn_id is required"},
        }.dump();
        response.add_header("Content-Type", "application/json");
        return with_cors(req, std::move(response));
    }

    const auto result = interrupting
        ? deps.session_client->interrupt_turn(
              session_id, parsed.expected_turn_id, parsed.input)
        : deps.session_client->steer_input(
              session_id, parsed.expected_turn_id, parsed.input);
    int status = 409;
    std::string code;
    switch (result.status) {
    case TurnSteerStatus::Accepted:
        status = 202;
        break;
    case TurnSteerStatus::InvalidInput:
        status = 400;
        code = "INVALID_TURN_INPUT";
        break;
    case TurnSteerStatus::UnknownSession:
        status = 404;
        code = "UNKNOWN_SESSION";
        break;
    case TurnSteerStatus::NoActiveTurn:
        code = "NO_ACTIVE_TURN";
        break;
    case TurnSteerStatus::NonSteerable:
        code = "TURN_NOT_STEERABLE";
        break;
    case TurnSteerStatus::TurnMismatch:
        code = "TURN_MISMATCH";
        break;
    case TurnSteerStatus::QueueFull:
        status = 429;
        code = "TURN_STEER_QUEUE_FULL";
        break;
    case TurnSteerStatus::NoPendingQuestion:
    case TurnSteerStatus::NotPending:
        // steer / interrupt 不会返回它们;只为让 switch 完整。
        code = "NO_PENDING_QUESTION";
        break;
    }

    crow::response response(status);
    if (result.accepted()) {
        json body = {
            {"accepted", true},
            {"turn_id", result.turn_id},
        };
        if (interrupting) body["interrupting"] = true;
        if (parsed.input.metadata.is_object()) {
            const std::string client_message_id =
                parsed.input.metadata.value(
                    "client_message_id", std::string{});
            if (!client_message_id.empty()) {
                body["client_message_id"] = client_message_id;
            }
        }
        response.body = body.dump();
    } else {
        json body = {
            {"error", code},
            {"message", result.message.empty()
                ? std::string(to_string(result.status))
                : result.message},
        };
        if (!result.turn_id.empty()) {
            body["active_turn_id"] = result.turn_id;
        }
        response.body = body.dump();
    }
    response.add_header("Content-Type", "application/json");
    return with_cors(req, std::move(response));
}

// 插话的「立即发送」/「撤回」。body: {client_message_id, expected_turn_id}(撤回不需要
// expected_turn_id)。插话已被模型读到或随回合结束丢弃时返回 409 STEER_NOT_PENDING,
// 什么都不改变;前端据此保持原状(已读到)或转回排队(已丢弃)。
crow::response WebServer::Impl::handle_steer_control_request(
    const crow::request& req,
    const std::string& session_id,
    bool send_now) {
    if (auto rejection = require_auth(req)) {
        return std::move(*rejection);
    }
    auto respond = [&](int status, json body) {
        crow::response response(status);
        response.body = body.dump();
        response.add_header("Content-Type", "application/json");
        return with_cors(req, std::move(response));
    };
    if (!deps.session_client) {
        return respond(503, {{"error", "SESSION_CLIENT_UNAVAILABLE"},
                             {"message", "session client unavailable"}});
    }
    const auto body = json::parse(req.body, nullptr, false);
    const std::string client_message_id = body.is_object() && body.contains("client_message_id")
        && body["client_message_id"].is_string() ? body["client_message_id"].get<std::string>() : "";
    const std::string expected_turn_id = body.is_object() && body.contains("expected_turn_id")
        && body["expected_turn_id"].is_string() ? body["expected_turn_id"].get<std::string>() : "";
    if (client_message_id.empty() || (send_now && expected_turn_id.empty())) {
        return respond(400, {{"error", "INVALID_TURN_INPUT"},
                             {"message", send_now
                                 ? "client_message_id and expected_turn_id are required"
                                 : "client_message_id is required"}});
    }
    const auto result = send_now
        ? deps.session_client->send_steer_now(session_id, expected_turn_id, client_message_id)
        : deps.session_client->withdraw_steer(session_id, client_message_id);
    if (result.accepted()) {
        json ok = {{"accepted", true}, {"turn_id", result.turn_id},
                   {"client_message_id", client_message_id}};
        if (send_now) ok["interrupting"] = true;
        else ok["withdrawn"] = true;
        return respond(send_now ? 202 : 200, std::move(ok));
    }
    int status = 409;
    std::string code;
    switch (result.status) {
    case TurnSteerStatus::InvalidInput: status = 400; code = "INVALID_TURN_INPUT"; break;
    case TurnSteerStatus::UnknownSession: status = 404; code = "UNKNOWN_SESSION"; break;
    case TurnSteerStatus::NoActiveTurn: code = "NO_ACTIVE_TURN"; break;
    case TurnSteerStatus::NonSteerable: code = "TURN_NOT_STEERABLE"; break;
    case TurnSteerStatus::TurnMismatch: code = "TURN_MISMATCH"; break;
    case TurnSteerStatus::QueueFull: status = 429; code = "TURN_STEER_QUEUE_FULL"; break;
    case TurnSteerStatus::NotPending:
    case TurnSteerStatus::NoPendingQuestion:
    case TurnSteerStatus::Accepted: code = "STEER_NOT_PENDING"; break;
    }
    json error = {{"error", code},
                  {"message", result.message.empty() ? std::string(to_string(result.status)) : result.message}};
    if (!result.turn_id.empty()) error["active_turn_id"] = result.turn_id;
    return respond(status, std::move(error));
}

// 提问挂起时的用户插话:body 与 turn/steer 同构(text / attachments /
// contexts / client_message_id / 可选 expected_turn_id),多一个必填的
// request_id(question_request.request_id)。接受即表示:该问题已以
// 「用户改为直接输入」收掉,输入会作为同回合 user 消息紧跟在工具结果之后
// 提交;问题已不再挂起时返回 409 NO_PENDING_QUESTION,输入未提交,前端
// 应退回普通发送 / 排队路径。
crow::response WebServer::Impl::handle_question_interject_request(
    const crow::request& req,
    const std::string& session_id) {
    if (auto rejection = require_auth(req)) {
        return std::move(*rejection);
    }
    if (!deps.session_client) {
        crow::response response(503);
        response.body = json{
            {"error", "SESSION_CLIENT_UNAVAILABLE"},
            {"message", "session client unavailable"},
        }.dump();
        response.add_header("Content-Type", "application/json");
        return with_cors(req, std::move(response));
    }

    auto parsed = parse_session_user_input_request(
        req.body, session_id, /*allow_worktree=*/false);
    if (!parsed.ok) {
        crow::response response(parsed.status);
        const bool unknown_session =
            parsed.status == 404 && parsed.error == "unknown session";
        response.body = json{
            {"error", unknown_session
                ? "UNKNOWN_SESSION"
                : "INVALID_TURN_INPUT"},
            {"message", parsed.error},
        }.dump();
        response.add_header("Content-Type", "application/json");
        return with_cors(req, std::move(response));
    }
    if (parsed.question_request_id.empty()) {
        crow::response response(400);
        response.body = json{
            {"error", "QUESTION_REQUEST_ID_REQUIRED"},
            {"message", "request_id is required"},
        }.dump();
        response.add_header("Content-Type", "application/json");
        return with_cors(req, std::move(response));
    }

    const auto result = deps.session_client->interject_question(
        session_id, parsed.question_request_id, parsed.input,
        parsed.expected_turn_id);
    int status = 409;
    std::string code;
    switch (result.status) {
    case TurnSteerStatus::Accepted:
        status = 202;
        break;
    case TurnSteerStatus::InvalidInput:
        status = 400;
        code = "INVALID_TURN_INPUT";
        break;
    case TurnSteerStatus::UnknownSession:
        status = 404;
        code = "UNKNOWN_SESSION";
        break;
    case TurnSteerStatus::NoActiveTurn:
        code = "NO_ACTIVE_TURN";
        break;
    case TurnSteerStatus::NonSteerable:
        code = "TURN_NOT_STEERABLE";
        break;
    case TurnSteerStatus::TurnMismatch:
        code = "TURN_MISMATCH";
        break;
    case TurnSteerStatus::QueueFull:
        status = 429;
        code = "TURN_STEER_QUEUE_FULL";
        break;
    case TurnSteerStatus::NoPendingQuestion:
        code = "NO_PENDING_QUESTION";
        break;
    case TurnSteerStatus::NotPending:
        // interject 不会返回它;只为让 switch 完整。
        code = "STEER_NOT_PENDING";
        break;
    }

    crow::response response(status);
    if (result.accepted()) {
        json body = {
            {"accepted", true},
            {"turn_id", result.turn_id},
            {"request_id", parsed.question_request_id},
        };
        if (parsed.input.metadata.is_object()) {
            const std::string client_message_id =
                parsed.input.metadata.value(
                    "client_message_id", std::string{});
            if (!client_message_id.empty()) {
                body["client_message_id"] = client_message_id;
            }
        }
        response.body = body.dump();
    } else {
        json body = {
            {"error", code},
            {"message", result.message.empty()
                ? std::string(to_string(result.status))
                : result.message},
        };
        if (!result.turn_id.empty()) {
            body["active_turn_id"] = result.turn_id;
        }
        response.body = body.dump();
    }
    response.add_header("Content-Type", "application/json");
    return with_cors(req, std::move(response));
}

void WebServer::Impl::register_sessions() {
        CROW_ROUTE(app, "/api/sessions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/session-search/sessions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/session-search/user-messages").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/session-search/requests/<string>/cancel").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/messages").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/runtime").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/sessions/<string>/messages/retry").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/trajectory").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/turn/steer").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/turn/interrupt").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/turn/steer/send-now").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/turn/steer/withdraw").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/questions/interject").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/export-markdown").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/attachments").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/attachments/<string>/blob").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/commands").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/side-question").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/side-chat/send").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/expert").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/permissions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/resume").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/archive").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/title").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/draft").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/todos").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/fork").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/file-checkpoints/<string>/restore").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });

        // GET /api/sessions: 内存活跃 + 磁盘历史合并去重。spec 9.3
        // 默认排除 spawn_subagent 子会话;?parent=<id> 反向查询——只返回该
        // 父会话派生的后台任务子会话(「后台任务」面板数据源)。
        CROW_ROUTE(app, "/api/sessions").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            SessionLoadTimer timer("session_list", "");
            if (auto rej = require_auth(req)) return std::move(*rej);
            const char* parent_raw = req.url_params.get("parent");
            const auto parent = parent_raw ? std::string(parent_raw) : std::string{};
            const bool no_workspace_only = session_list_no_workspace_scope(req.url_params.get("scope"));
            auto workspace = compatibility_workspace();
            if (!parent.empty()) {
                if (auto resolved = resolve_session_workspace(parent)) workspace = *resolved;
            }
            const auto requested_limit = parse_session_list_limit(req.url_params.get("limit"));
            const int limit = parent.empty() ? 0 : (requested_limit > 0 ? requested_limit : 100);
            auto arr = sessions_for_workspace(
                workspace, archived_query_requested(req),
                /*include_no_workspace=*/parent.empty(),
                parent, limit, nullptr, no_workspace_only);
            crow::response r(arr.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // GET /api/session-search/sessions: global, unarchived top-level
        // session catalog. Workspace visibility is descriptive metadata and
        // never a discovery boundary.
        CROW_ROUTE(app, "/api/session-search/sessions").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const std::string request_id =
                trim_query_param(req.url_params.get("request_id"));
            if (!valid_search_request_id(request_id)) {
                crow::response r(400);
                r.body = R"({"error":"invalid request_id"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            const std::string query = trim_query_param(req.url_params.get("q"));
            const std::string cursor = trim_query_param(req.url_params.get("cursor"));
            const int limit = parse_search_limit(req.url_params.get("limit"));
            const auto page = global_session_search->search_sessions(
                request_id, query, static_cast<std::size_t>(limit), cursor);
            if (page.cursor_stale) {
                crow::response r(409);
                r.body = json{
                    {"error", "SESSION_SEARCH_CURSOR_STALE"},
                    {"message", "search catalog changed; restart from the first page"},
                    {"progress", global_search_progress_to_json(page.progress)},
                }.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            json sessions = json::array();
            for (const auto& entry : page.entries) {
                sessions.push_back(global_search_entry_to_json(entry));
            }
            json body{
                {"sessions", sessions},
                {"errors", global_search_errors_to_json(page.errors)},
                {"progress", global_search_progress_to_json(page.progress)},
            };
            if (page.next_cursor) {
                body["next_cursor"] = *page.next_cursor;
            } else {
                body["next_cursor"] = nullptr;
            }
            crow::response r(body.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/session-search/user-messages").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            const std::string query = trim_query_param(req.url_params.get("q"));
            const std::string request_id =
                trim_query_param(req.url_params.get("request_id"));
            const int limit = parse_search_limit(req.url_params.get("limit"));
            if (!valid_search_request_id(request_id)) {
                crow::response r(400);
                r.body = R"({"error":"invalid request_id"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (query.empty()) {
                crow::response r(json{
                    {"matches", json::array()},
                    {"progress", json{
                        {"scanned_projects", 0},
                        {"total_projects", 0},
                        {"complete", true},
                    }},
                }.dump());
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (query.size() > 512) {
                crow::response r(400);
                r.body = R"({"error":"query too long"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const auto page = global_session_search->search_user_messages_batch(
                request_id, query, static_cast<std::size_t>(limit));
            if (page.cancelled) {
                crow::response r(409);
                r.body = json{
                    {"error", "SESSION_SEARCH_CANCELLED"},
                    {"message", "search request was cancelled"},
                }.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            json matches = json::array();
            for (const auto& entry : page.entries) {
                matches.push_back(global_search_entry_to_json(entry));
            }
            for (const auto& error : page.errors) {
                LOG_WARN("[web] global session search " + error.stage +
                         " failed for " + error.project_dir + ": " + error.message);
            }
            crow::response r(json{
                {"matches", matches},
                {"errors", global_search_errors_to_json(page.errors)},
                {"progress", json{
                    {"scanned_projects", page.scanned_projects},
                    {"total_projects", page.total_projects},
                    {"complete", page.complete},
                }},
            }.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/session-search/requests/<string>/cancel").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& request_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!valid_search_request_id(request_id) || request_id.empty()) {
                crow::response r(400);
                r.body = R"({"error":"invalid request_id"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            const bool first = global_session_search->cancel(request_id);
            crow::response r(json{
                {"request_id", request_id},
                {"cancelled", true},
                {"already_cancelled", !first},
            }.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions: 新建 session,返回 {session_id}。spec 9.4
        CROW_ROUTE(app, "/api/sessions").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_client) {
                crow::response r(503);
                r.body = R"({"error":"session client unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto ws = compatibility_workspace();
            SessionOptions opts;
            if (auto err = parse_session_options(req, ws, opts)) return std::move(*err);

            std::string id;
            try {
                {
                    std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
                    refresh_default_session_preferences_for_new_session_locked();
                }
                id = deps.session_client->create_session(opts);
            } catch (const SessionReasoningValidationError& ex) {
                crow::response r(400);
                r.body = json{{"error", "INVALID_REASONING_EFFORT"},
                              {"message", ex.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            } catch (const std::invalid_argument& ex) {
                crow::response r(400);
                r.body = json{{"error", "INVALID_EXPERT"},
                              {"message", ex.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            } catch (const std::exception& ex) {
                return session_route_failure(req, "SESSION_CREATE_FAILED", opts.cwd, ex);
            }
            LOG_INFO("[web] compatibility /api/sessions create id=" + id + " cwd=" + ws.cwd);
            if (global_session_search) {
                global_session_search->invalidate_project(ws.hash);
            }
            crow::response r(201);
            r.body = json{
                {"session_id", id},
                {"id", id},
                {"workspace_hash", opts.no_workspace ? std::string{} : ws.hash},
                {"cwd", opts.no_workspace ? std::string{} : ws.cwd},
                {"working_cwd", opts.no_workspace
                    ? no_workspace_session_cwd(id, no_workspace_cache_root())
                    : ws.cwd},
                {"no_workspace", opts.no_workspace},
                {"expert_id", opts.expert_id}
            }.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/resume: 把磁盘历史恢复进当前 daemon。
        CROW_ROUTE(app, "/api/sessions/<string>/resume").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_client) {
                crow::response r(503);
                r.body = R"({"error":"session client unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto ws = compatibility_workspace();
            SessionOptions opts;
            opts.cwd = ws.cwd;
            opts.workspace_hash = ws.hash;
            auto project_dir = workspace_project_dir(ws);
            auto meta = SessionStorage::read_meta(SessionStorage::meta_path(project_dir, id));
            if (meta.id.empty()) {
                if (auto no_workspace_meta = find_no_workspace_session_meta(id)) {
                    meta = *no_workspace_meta;
                    opts.cwd = meta.cwd.empty()
                        ? no_workspace_session_cwd(id, no_workspace_cache_root())
                        : meta.cwd;
                    project_dir = SessionStorage::get_project_dir(opts.cwd);
                    opts.no_workspace = true;
                    opts.workspace_hash.clear();
                }
            }
            if (meta.no_workspace) {
                opts.no_workspace = true;
                if (!meta.cwd.empty()) opts.cwd = meta.cwd;
                opts.workspace_hash.clear();
            }
            if (auto lease = SessionWriterLease::read(project_dir, id)) {
                const bool other_pid = lease->pid != 0 && lease->pid != daemon::current_pid();
                const auto age_ms = SessionWriterLease::now_ms() - lease->updated_at_ms;
                const bool fresh = lease->updated_at_ms > 0 &&
                                   age_ms >= 0 &&
                                   age_ms <= SessionWriterLease::kDefaultStaleMs;
                if (other_pid && fresh && daemon::is_pid_alive(lease->pid)) {
                    crow::response r(409);
                    r.body = json{
                        {"error", "session already active"},
                        {"pid", lease->pid},
                        {"surface", lease->surface}
                    }.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
            }
            // SessionRegistry 在内部短持共享锁复制 config+revision，随后释放
            // 再解析 jsonl/构造 Provider；路由不可在外层重复获取同一 shared_mutex。
            bool resumed = false;
            try {
                resumed = deps.session_client->resume_session(id, opts);
            } catch (const std::exception& ex) {
                return session_route_failure(req, "SESSION_RESUME_FAILED", opts.cwd, ex);
            }
            if (!resumed) {
                if (SessionStorage::has_incompatible_pid_session_files(project_dir, id)) {
                    crow::response r(409);
                    r.body = json{
                        {"error", "old session data incompatible"},
                        {"message", "PID-suffixed session data is no longer supported. Delete the old project session data under ~/.acecode/projects and start a new session."}
                    }.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                crow::response r(404);
                r.body = R"({"error":"session not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto resumed_entry = deps.session_registry
                ? deps.session_registry->acquire(id)
                : nullptr;
            const WorktreeSessionInfo worktree = resumed_entry && resumed_entry->sm
                ? resumed_entry->sm->active_worktree()
                : WorktreeSessionInfo{};
            json body{
                {"session_id", id},
                {"id", id},
                {"active", true},
                {"workspace_hash", opts.no_workspace ? std::string{} : ws.hash},
                {"cwd", opts.no_workspace ? std::string{} : ws.cwd},
                {"working_cwd", worktree.active()
                    ? worktree.worktree_path : (opts.cwd.empty() ? ws.cwd : opts.cwd)},
                {"worktree", nullptr},
                {"no_workspace", opts.no_workspace}
            };
            if (worktree.active()) {
                body["worktree"] = {{"name", worktree.worktree_name},
                                    {"branch", worktree.worktree_branch},
                                    {"path", worktree.worktree_path}};
            }
            crow::response r(200);
            r.body = body.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/sessions/<string>/archive").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            return set_session_archive_state(req, compatibility_workspace(), id, true);
        });

        CROW_ROUTE(app, "/api/sessions/<string>/archive").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            return set_session_archive_state(req, compatibility_workspace(), id, false);
        });

        CROW_ROUTE(app, "/api/sessions/<string>/title").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            return set_session_title_response(req, compatibility_workspace(), id);
        });

        CROW_ROUTE(app, "/api/sessions/<string>/draft").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            return get_session_input_draft(req, compatibility_workspace(), id);
        });

        CROW_ROUTE(app, "/api/sessions/<string>/draft").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            return set_session_input_draft(req, compatibility_workspace(), id);
        });

        CROW_ROUTE(app, "/api/sessions/<string>/todos").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            return clear_session_todos(req, compatibility_workspace(), id);
        });

        // DELETE /api/sessions/:id: 销毁(内存)。spec 9.5
        // ?purge=1: 永久删除磁盘数据。允许已归档主会话与 spawn_subagent
        // 子会话;普通主会话仍拒绝,运行中目标需先中止。
        // 注意: 用 Delete(混合大小写)避免 Windows <windows.h> 把 DELETE 宏化掉。
        CROW_ROUTE(app, "/api/sessions/<string>").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_client) {
                return with_cors(req, crow::response(503));
            }
            const char* purge_raw = req.url_params.get("purge");
            const bool purge = purge_raw &&
                (std::string(purge_raw) == "1" || std::string(purge_raw) == "true");
            if (!purge) {
                deps.session_client->destroy_session(id);
                return with_cors(req, crow::response(204));
            }
            return purge_session_data(req, compatibility_workspace(), id);
        });

        // GET /api/sessions/:id/runtime: 前端卡住检测的轻量探针。只读内存,不碰磁盘:
        // 页面认为回合还在跑、却很久没收到事件时,用它核对服务端是否真的还忙、
        // 事件 seq 走到了哪、分发器实例是否换过。会话未加载时 active=false、busy=false。
        CROW_ROUTE(app, "/api/sessions/<string>/runtime").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            json body{{"session_id", id}, {"active", false}, {"busy", false}};
            if (deps.session_registry) {
                if (auto entry = deps.session_registry->acquire(id)) {
                    if (entry->loop) {
                        body["active"] = true;
                        body["busy"] = entry->loop->is_busy();
                        const std::string active_turn_id = entry->loop->active_turn_id();
                        if (!active_turn_id.empty()) body["active_turn_id"] = active_turn_id;
                        append_session_event_cursor(body, *entry->loop);
                    }
                }
            }
            crow::response response(body.dump());
            response.add_header("Content-Type", "application/json");
            response.add_header("Cache-Control", "no-store");
            return with_cors(req, std::move(response));
        });

        // GET /api/sessions/:id/messages?since=N: 拉历史 + 缓存事件。spec 9.6
        // v1: 只回放 EventDispatcher 缓存里 seq > since 的事件。完整磁盘历史
        // 由 GET /api/sessions/:id 取(若需要)。这里强调"轻量补齐",前端
        // WS 重连时 ?since=N 用同样语义。
        CROW_ROUTE(app, "/api/sessions/<string>/messages").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& id) {
            try {
            SessionLoadTimer timer("history", id);
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::uint64_t since = 0;
            if (auto s = req.url_params.get("since")) since = parse_seq(s);
            const std::string workspace_hash_hint =
                req.url_params.get("workspace")
                ? std::string(req.url_params.get("workspace"))
                : std::string{};

            const auto history = parse_history_request(
                req.url_params.get("limit"), req.url_params.get("before"),
                req.url_params.get("after"), req.url_params.get("from_position"),
                req.url_params.get("from_ordinal"), since);
            if (!history.error.empty()) {
                crow::response response(400, json{{"error", "BAD_REQUEST"}, {"message", history.error}}.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            }
            if (history.paged) {
                std::string path;
                if (deps.session_registry) {
                    if (auto entry = deps.session_registry->acquire(id)) {
                        path = SessionStorage::session_path(SessionStorage::get_project_dir(entry->cwd), id);
                    }
                }
                if (path.empty()) {
                    std::vector<std::string> directories;
                    if (!workspace_hash_hint.empty()) {
                        if (auto workspace = resolve_workspace(workspace_hash_hint)) {
                            directories.push_back(workspace_project_dir(*workspace));
                        }
                    }
                    directories.push_back(SessionStorage::get_project_dir(deps.cwd));
                    path = find_session_history_file(directories, id, [this, &id] {
                        const auto meta = find_no_workspace_session_meta(id);
                        return meta ? SessionStorage::get_project_dir(meta->cwd) : std::string{};
                    });
                }
                if (path.empty()) {
                    crow::response response(404, R"({"error":"SESSION_NOT_FOUND"})");
                    response.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(response));
                }
                SessionHistoryPage page;
                try {
                    page = load_session_history_page(path, history.request);
                } catch (const std::invalid_argument& error) {
                    crow::response response(400, json{{"error", "BAD_REQUEST"}, {"message", error.what()}}.dump());
                    response.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(response));
                }
                json messages = json::array();
                for (const auto& item : page.messages) {
                    auto payload = chat_message_to_json(item.message);
                    payload["message_position"] = std::to_string(item.offset);
                    payload["history_cursor"] = item.cursor;
                    messages.push_back(std::move(payload));
                }
                json wrapper{{"messages", std::move(messages)}, {"events", json::array()},
                             {"has_more", page.has_more}, {"after", page.after},
                             {"turn_truncated", page.turn_truncated}};
                if (page.has_more) wrapper["before"] = page.before;
                append_session_runtime_snapshot(wrapper, id);
                crow::response response(wrapper.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            }

            // 用 subscribe(since_seq) 触发 replay,回调里收集事件;然后立刻
            // unsubscribe。因为 EventDispatcher 的 replay 是同步的,subscribe
            // 返回前已 push 完所有补帧。
            json arr = json::array();
            std::string workspace_hash;
            std::string session_cwd;
            if (deps.session_registry) {
                if (auto entry = deps.session_registry->acquire(id)) {
                    workspace_hash = entry->workspace_hash;
                    session_cwd = entry->cwd;
                }
            }
            if (deps.session_client) {
                auto sub = deps.session_client->subscribe(id,
                    [&arr, &id, &workspace_hash, &session_cwd](const SessionEvent& e) {
                        arr.push_back(session_event_to_json(e, id, workspace_hash, session_cwd));
                    },
                    since);
                if (sub != 0) deps.session_client->unsubscribe(id, sub);
            }

            // 同时附加磁盘 ChatMessage 历史(供首次连接补齐 LLM 上下文)
            // 仅当 since=0 时返回,避免重连时重复推。
            if (since == 0 && deps.session_registry) {
                if (auto entry = deps.session_registry->acquire(id)) {
                    if (entry->sm) {
                        json msgs = json::array();
                        for (const auto& m : entry->sm->load_active_messages()) {
                            if (is_file_checkpoint_message(m)) continue;
                            if (is_compact_checkpoint_message(m)) continue;
                            if (is_hidden_goal_context_message(m)) continue;
                            msgs.push_back(chat_message_to_json(m));
                        }
                        json wrapper;
                        wrapper["events"]   = std::move(arr);
                        wrapper["messages"] = std::move(msgs);
                        append_session_runtime_snapshot(wrapper, id);
                        crow::response r(wrapper.dump());
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                }

                std::vector<std::string> project_dirs;
                auto append_project_dir =
                    [&project_dirs](const std::string& cwd) {
                        if (cwd.empty()) return;
                        const auto project_dir =
                            SessionStorage::get_project_dir(cwd);
                        if (std::find(
                                project_dirs.begin(),
                                project_dirs.end(),
                                project_dir) == project_dirs.end()) {
                            project_dirs.push_back(project_dir);
                        }
                    };
                if (!workspace_hash_hint.empty()) {
                    if (auto workspace =
                            resolve_workspace(workspace_hash_hint)) {
                        append_project_dir(workspace->cwd);
                    }
                }
                append_project_dir(deps.cwd);
                const auto history_file = find_session_history_file(project_dirs, id, [this, &id] {
                    const auto meta = find_no_workspace_session_meta(id);
                    return meta && !meta->cwd.empty()
                        ? SessionStorage::get_project_dir(meta->cwd) : std::string{};
                });
                if (!history_file.empty()) {
                    json msgs = json::array();
                    for (const auto& m : SessionStorage::load_messages(history_file)) {
                        if (is_file_checkpoint_message(m)) continue;
                        if (is_compact_checkpoint_message(m)) continue;
                        if (is_hidden_goal_context_message(m)) continue;
                        msgs.push_back(chat_message_to_json(m));
                    }
                    json wrapper;
                    wrapper["events"]   = std::move(arr);
                    wrapper["messages"] = std::move(msgs);
                    append_session_runtime_snapshot(wrapper, id);
                    crow::response r(wrapper.dump());
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
            }

            crow::response r(arr.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
            } catch (const HistorySnapshotChanged&) {
                crow::response response(409, R"({"error":"HISTORY_CURSOR_STALE","message":"Session history changed; reload the tail"})");
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            }
        });

        // GET /api/sessions/:id/trajectory: durable precise records plus the
        // canonical transcript facts that predate trajectory recording.
        CROW_ROUTE(app, "/api/sessions/<string>/trajectory").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            auto error_response = [this, &req](int status,
                                               const std::string& message) {
                crow::response r(status);
                r.body = json{{"error", message}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            const std::uint64_t after = req.url_params.get("after")
                ? parse_seq(req.url_params.get("after"))
                : 0;
            const std::size_t legacy_after = static_cast<std::size_t>(
                req.url_params.get("legacy_after")
                    ? parse_seq(req.url_params.get("legacy_after"))
                    : 0);
            const bool tail = req.url_params.get("tail") &&
                std::string(req.url_params.get("tail")) != "0";
            const bool has_before = req.url_params.get("before") != nullptr;
            const std::uint64_t before = has_before
                ? parse_seq(req.url_params.get("before"))
                : 0;
            const bool has_legacy_before =
                req.url_params.get("legacy_before") != nullptr;
            const std::size_t legacy_before = static_cast<std::size_t>(
                has_legacy_before
                    ? parse_seq(req.url_params.get("legacy_before"))
                    : 0);
            const std::uint64_t raw_limit = req.url_params.get("limit")
                ? parse_seq(req.url_params.get("limit"))
                : kSessionTrajectoryDefaultPageSize;
            const std::size_t limit = std::clamp<std::size_t>(
                raw_limit == 0
                    ? kSessionTrajectoryDefaultPageSize
                    : static_cast<std::size_t>(std::min<std::uint64_t>(
                          raw_limit, kSessionTrajectoryMaxPageSize)),
                1,
                kSessionTrajectoryMaxPageSize);
            const std::string workspace_hash_hint =
                req.url_params.get("workspace")
                    ? std::string(req.url_params.get("workspace"))
                    : std::string{};

            std::shared_ptr<SessionEntry> active_entry;
            if (deps.session_registry) {
                active_entry = deps.session_registry->acquire(id);
                if (active_entry && !workspace_hash_hint.empty()) {
                    const std::string active_hash = active_entry->no_workspace
                        ? std::string{}
                        : (!active_entry->workspace_hash.empty()
                              ? active_entry->workspace_hash
                              : compute_cwd_hash(active_entry->cwd));
                    if (active_hash != workspace_hash_hint) {
                        return error_response(404, "session not found");
                    }
                }
            }

            const auto workspace =
                resolve_session_workspace(id, workspace_hash_hint);
            if (!workspace.has_value()) {
                return error_response(404, "workspace not found");
            }
            auto maybe_meta = find_session_meta_for_workspace(*workspace, id);
            if (!maybe_meta.has_value()) {
                return error_response(404, "session not found");
            }
            SessionMeta meta = *maybe_meta;
            if (!workspace_hash_hint.empty()) {
                const std::string meta_hash = meta.no_workspace
                    ? std::string{}
                    : compute_cwd_hash(meta.cwd.empty()
                          ? workspace->cwd
                          : meta.cwd);
                if (meta_hash != workspace_hash_hint) {
                    return error_response(404, "session not found");
                }
            }

            std::vector<ChatMessage> messages;
            const bool active_matches = active_entry &&
                (active_entry->no_workspace
                    ? meta.no_workspace
                    : session_entry_matches_workspace(
                          *active_entry, *workspace));
            if (active_matches && active_entry->sm) {
                const auto active_meta = active_entry->sm->load_session_meta(id);
                if (!active_meta.id.empty()) meta = active_meta;
                messages = active_entry->sm->load_active_messages();
            }

            const std::string session_cwd = meta.cwd.empty()
                ? workspace->cwd
                : meta.cwd;
            const auto project_dir = SessionStorage::get_project_dir(session_cwd);
            if (messages.empty()) {
                const auto candidates =
                    SessionStorage::find_session_files(project_dir, id);
                if (!candidates.empty()) {
                    messages = SessionStorage::load_messages(
                        candidates.front().jsonl_path);
                }
            }

            const auto trajectory_path =
                SessionTrajectoryStorage::file_path(project_dir, id);
            SessionTrajectoryLoadDiagnostics coverage_diagnostics;
            const auto precise_records = SessionTrajectoryStorage::load_all(
                trajectory_path, &coverage_diagnostics);
            SessionTrajectoryPage precise_page;
            precise_page.diagnostics = coverage_diagnostics;
            bool recorded_has_older = false;
            if (tail) {
                std::size_t end = precise_records.size();
                if (has_before) {
                    const auto boundary = std::lower_bound(
                        precise_records.begin(),
                        precise_records.end(),
                        before,
                        [](const SessionTrajectoryRecord& record,
                           std::uint64_t sequence) {
                            return record.sequence < sequence;
                        });
                    end = static_cast<std::size_t>(
                        std::distance(precise_records.begin(), boundary));
                }
                const std::size_t begin = end > limit ? end - limit : 0;
                precise_page.records.insert(
                    precise_page.records.end(),
                    precise_records.begin() + static_cast<std::ptrdiff_t>(begin),
                    precise_records.begin() + static_cast<std::ptrdiff_t>(end));
                recorded_has_older = begin > 0;
            } else {
                for (const auto& record : precise_records) {
                    if (record.sequence <= after) continue;
                    if (precise_page.records.size() >= limit) {
                        precise_page.has_more = true;
                        break;
                    }
                    precise_page.records.push_back(record);
                }
            }
            precise_page.next_after = precise_page.records.empty()
                ? after
                : precise_page.records.back().sequence;

            LegacyTrajectoryPage legacy_page;
            bool legacy_has_older = false;
            if (tail) {
                const auto legacy_probe = project_legacy_trajectory(
                    messages, precise_records, 0, 1);
                const std::size_t end = has_legacy_before
                    ? std::min(legacy_before, legacy_probe.total)
                    : legacy_probe.total;
                const std::size_t begin = end > limit ? end - limit : 0;
                if (begin < end) {
                    legacy_page = project_legacy_trajectory(
                        messages, precise_records, begin, end - begin);
                } else {
                    legacy_page = legacy_probe;
                    legacy_page.records.clear();
                    legacy_page.next_after = end;
                    legacy_page.has_more = false;
                }
                legacy_has_older = begin > 0;
            } else {
                legacy_page = project_legacy_trajectory(
                    messages, precise_records, legacy_after, limit);
            }

            json records = json::array();
            for (const auto& record : legacy_page.records) {
                records.push_back(record);
            }
            for (const auto& record : precise_page.records) {
                auto encoded = session_trajectory_record_to_json(record);
                encoded["source"] = "recorded";
                records.push_back(std::move(encoded));
            }

            const bool has_precise = !precise_records.empty();
            const bool has_legacy = legacy_page.total > 0;
            const std::string source = has_precise && has_legacy
                ? "mixed"
                : (has_precise ? "recorded"
                               : (has_legacy ? "legacy" : "empty"));
            const json first_sequence = precise_page.records.empty()
                ? json(nullptr)
                : json(precise_page.records.front().sequence);
            const json legacy_first_index = legacy_page.records.empty()
                ? json(nullptr)
                : legacy_page.records.front().value(
                      "legacy_index", json(nullptr));
            const std::uint64_t recorded_latest_sequence =
                precise_records.empty() ? 0 : precise_records.back().sequence;
            const bool page_has_more = tail
                ? recorded_has_older || legacy_has_older
                : precise_page.has_more || legacy_page.has_more;
            json body{
                {"schema_version", kSessionTrajectorySchemaVersion},
                {"session_id", id},
                {"workspace_hash", meta.no_workspace
                    ? std::string{}
                    : compute_cwd_hash(session_cwd)},
                {"no_workspace", meta.no_workspace},
                {"source", source},
                {"records", std::move(records)},
                {"next_after", precise_page.next_after},
                {"legacy_next_after", legacy_page.next_after},
                {"has_more", page_has_more},
                {"recorded_has_more", tail
                    ? recorded_has_older
                    : precise_page.has_more},
                {"legacy_has_more", tail
                    ? legacy_has_older
                    : legacy_page.has_more},
                {"recorded_has_older", recorded_has_older},
                {"legacy_has_older", legacy_has_older},
                {"first_sequence", first_sequence},
                {"legacy_first_index", legacy_first_index},
                {"recorded_latest_sequence", recorded_latest_sequence},
                {"legacy_total", legacy_page.total},
                {"missing_capabilities", legacy_page.missing_capabilities},
                {"diagnostics", {
                    {"malformed_complete_records",
                     coverage_diagnostics.malformed_complete_records},
                    {"ignored_partial_tail",
                     coverage_diagnostics.ignored_partial_tail},
                    {"recovered_unterminated_record",
                     coverage_diagnostics.recovered_unterminated_record},
                }},
            };
            crow::response r(body.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/export-markdown: 用原生“另存为”导出完整可见 transcript。
        // 文件选择和最终写盘都留在 daemon,避免浏览器下载权限/路径能力不足。
        CROW_ROUTE(app, "/api/sessions/<string>/export-markdown").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            auto export_error = [this, &req](int status, const std::string& message) {
                crow::response r(status);
                r.body = json{{"ok", false}, {"error", message}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            std::string workspace_hash_hint;
            if (!req.body.empty()) {
                try {
                    const auto body = json::parse(req.body);
                    if (!body.is_object()) return export_error(400, "bad json");
                    workspace_hash_hint = body.value("workspace_hash", std::string{});
                } catch (const std::exception& e) {
                    return export_error(400, std::string("bad json: ") + e.what());
                }
            }

            const auto workspace = resolve_session_workspace(id, workspace_hash_hint);
            if (!workspace.has_value()) return export_error(404, "workspace not found");
            auto maybe_meta = find_session_meta_for_workspace(*workspace, id);
            if (!maybe_meta.has_value()) return export_error(404, "session not found");

            SessionMeta meta = *maybe_meta;
            std::vector<ChatMessage> messages;
            if (auto entry = active_session_entry_for_workspace(*workspace, id)) {
                if (entry->sm) {
                    const auto active_meta = entry->sm->load_session_meta(id);
                    if (!active_meta.id.empty()) meta = active_meta;
                    messages = entry->sm->load_active_messages();
                }
            }
            if (messages.empty()) {
                const std::string session_cwd = meta.cwd.empty() ? workspace->cwd : meta.cwd;
                const auto project_dir = SessionStorage::get_project_dir(session_cwd);
                const auto candidates = SessionStorage::find_session_files(project_dir, id);
                if (!candidates.empty()) {
                    messages = SessionStorage::load_messages(candidates.front().jsonl_path);
                }
            }

            std::vector<ChatMessage> visible_messages;
            visible_messages.reserve(messages.size());
            for (const auto& message : messages) {
                if (is_file_checkpoint_message(message)) continue;
                if (is_compact_checkpoint_message(message)) continue;
                if (is_hidden_goal_context_message(message)) continue;
                visible_messages.push_back(message);
            }

            if (!deps.native_folder_picker_enabled) {
                return export_error(501, "native save-file picker unavailable");
            }
            if (!deps.native_save_file_picker) {
                return export_error(503, "native save-file picker callback unavailable");
            }
            const std::string suggested_filename =
                session_export::suggested_markdown_filename(
                    meta.title.empty() ? meta.summary : meta.title,
                    meta.id.empty() ? id : meta.id);
            const auto picked = deps.native_save_file_picker(suggested_filename);
            if (!picked.error.empty()) {
                return export_error(500, picked.error);
            }
            if (!picked.path.has_value() || picked.path->empty()) {
                crow::response r(200);
                r.body = json{{"ok", true}, {"cancelled", true}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto output_path = path_from_utf8(*picked.path);
            if (output_path.extension().empty()) output_path += ".md";
            if (!output_path.is_absolute() || output_path.filename().empty()) {
                return export_error(400, "destination file path unavailable");
            }

            const auto destination_directory = output_path.parent_path();
            std::error_code ec;
            if (!std::filesystem::is_directory(destination_directory, ec) || ec) {
                return export_error(400, "destination directory unavailable");
            }
            ec.clear();
            if (std::filesystem::is_directory(output_path, ec) && !ec) {
                return export_error(400, "destination file path unavailable");
            }

            const std::string filename = path_to_utf8(output_path.filename());
            const std::string markdown = session_export::build_markdown(meta, visible_messages);
            std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
            if (!output) return export_error(500, "unable to create Markdown file");
            output.write(markdown.data(), static_cast<std::streamsize>(markdown.size()));
            output.flush();
            if (!output) return export_error(500, "unable to write Markdown file");

            LOG_INFO("[web] exported session Markdown id=" + id +
                     " filename=" + filename);
            crow::response r(200);
            r.body = json{{"ok", true}, {"cancelled", false}, {"filename", filename}}.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/attachments: either upload a session snapshot
        // as JSON {name,mime_type,data_base64[,origin,paste]}, create a Desktop
        // source-path reference with {name,mime_type,source_path,
        // reference_only:true}, or copy a home draft pasted-text attachment
        // into this session with {from_workspace_draft:{workspace,id}}.
        CROW_ROUTE(app, "/api/sessions/<string>/attachments").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto entry = deps.session_registry->acquire(id);
            if (!entry) {
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::string name;
            std::string mime_type;
            std::string data_base64;
            std::string source_path;
            bool reference_only = false;
            json upload_body;
            try {
                upload_body = json::parse(req.body);
                auto& j = upload_body;
                if (!j.is_object()) {
                    crow::response r(400);
                    r.body = R"({"error":"request body must be an object"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                if (j.contains("name") && j["name"].is_string()) {
                    name = j["name"].get<std::string>();
                }
                if (j.contains("mime_type") && j["mime_type"].is_string()) {
                    mime_type = j["mime_type"].get<std::string>();
                }
                if (j.contains("data_base64") && j["data_base64"].is_string()) {
                    // Move out: the parsed body stays alive for the origin/import checks.
                    data_base64 = std::move(j["data_base64"].get_ref<std::string&>());
                }
                if (j.contains("source_path")) {
                    if (!j["source_path"].is_string()) {
                        crow::response r(400);
                        r.body = R"({"error":"source_path must be a string"})";
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                    source_path = j["source_path"].get<std::string>();
                }
                if (j.contains("reference_only")) {
                    if (!j["reference_only"].is_boolean()) {
                        crow::response r(400);
                        r.body = R"({"error":"reference_only must be a boolean"})";
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                    reference_only = j["reference_only"].get<bool>();
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const std::string project_dir = SessionStorage::get_project_dir(entry->cwd);
            std::string error;
            std::optional<AttachmentRecord> record;
            const auto respond_json = [&](int status, json body) {
                crow::response r(status);
                r.body = body.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };
            if (upload_body.contains("from_workspace_draft") &&
                !upload_body["from_workspace_draft"].is_null()) {
                // Import a home draft pasted-text attachment. The workspace is
                // the draft's own scope (store_scope on the composer part),
                // which can differ from this session's workspace: a
                // no-workspace home draft may be sent into a real workspace.
                if (upload_body.contains("data_base64") || !source_path.empty() ||
                    upload_body.contains("reference_only") ||
                    upload_body.contains("origin") || upload_body.contains("paste")) {
                    return respond_json(400, {{"error",
                        "from_workspace_draft cannot be combined with attachment data"}});
                }
                const auto& import = upload_body["from_workspace_draft"];
                if (!import.is_object() || !import.contains("workspace") ||
                    !import["workspace"].is_string() || !import.contains("id") ||
                    !import["id"].is_string()) {
                    return respond_json(400, {{"error",
                        "from_workspace_draft requires string workspace and id"}});
                }
                const auto location = workspace_draft_location(
                    import["workspace"].get<std::string>());
                if (!location) return respond_json(404, {{"error", "workspace not found"}});
                const auto source = load_attachment(
                    path_to_utf8(location->attachment_project_dir),
                    kWorkspaceDraftAttachmentOwner, import["id"].get<std::string>(), &error);
                if (!source || !is_pasted_text_attachment(*source)) {
                    return respond_json(404, {{"error", "workspace draft attachment not found"}});
                }
                std::error_code exists_ec;
                if (!std::filesystem::exists(path_from_utf8(source->path), exists_ec)) {
                    return respond_json(404, {{"error",
                        "workspace draft attachment is no longer available"}});
                }
                record = copy_attachment_to_session(project_dir, id, *source, error);
                if (!record) {
                    return respond_json(500, {{"error", error.empty()
                        ? "failed to import workspace draft attachment" : error}});
                }
                return respond_json(201, {{"attachment", attachment_to_json(*record)}});
            }
            if (reference_only) {
                if (upload_body.contains("origin") && !upload_body["origin"].is_null()) {
                    return respond_json(400, {{"error",
                        "pasted text attachments must include their data"}});
                }
                if (source_path.empty()) {
                    crow::response r(400);
                    r.body = R"({"error":"source_path is required for an attachment reference"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                if (!data_base64.empty()) {
                    crow::response r(400);
                    r.body = R"({"error":"attachment references must not include data_base64"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                record = save_attachment_reference(
                    project_dir, id, name, mime_type, source_path, &error);
            } else {
                auto decoded = base64_decode(data_base64);
                if (!decoded.has_value()) {
                    crow::response r(400);
                    r.body = R"({"error":"invalid base64 attachment data"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                std::string().swap(data_base64);  // large pastes: free the encoded copy

                json initial_metadata = json::object();
                if (!apply_pasted_text_upload_metadata(upload_body, initial_metadata, error)) {
                    crow::response r(400);
                    r.body = json{{"error", error}}.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                if (!source_path.empty()) {
                    auto verified = verified_attachment_source_path(source_path, error);
                    if (!verified.has_value()) {
                        crow::response r(400);
                        r.body = json{{"error", error.empty()
                            ? "attachment source path is unavailable" : error}}.dump();
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                    initial_metadata["source_path"] = *verified;
                }
                record = save_attachment(
                    project_dir, id, name, mime_type, *decoded, &error, initial_metadata);
            }
            if (!record.has_value()) {
                crow::response r(400);
                r.body = json{{"error", error.empty() ? "failed to save attachment" : error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(201);
            r.body = json{{"attachment", attachment_to_json(*record)}}.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/sessions/<string>/attachments/<string>/blob").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& id, const std::string& attachment_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto entry = deps.session_registry->acquire(id);
            if (!entry) {
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const std::string project_dir = SessionStorage::get_project_dir(entry->cwd);
            std::string error;
            auto record = load_attachment(project_dir, id, attachment_id, &error);
            if (!record.has_value()) {
                crow::response r(404);
                r.body = json{{"error", error.empty() ? "attachment not found" : error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto bytes = read_attachment_bytes(*record, kMaxAttachmentBytes, &error);
            if (!bytes.has_value()) {
                crow::response r(404);
                r.body = json{{"error", error.empty() ? "attachment not found" : error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(200);
            r.body = std::move(*bytes);
            r.add_header("Content-Type", record->mime_type.empty()
                ? "application/octet-stream"
                : record->mime_type);
            r.add_header("Cache-Control", "private, max-age=3600");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/messages: 向 daemon 入队用户输入。WebSocket
        // 只负责观察事件流,这样切换会话/关闭当前连接不会中断后台 AgentLoop。
        CROW_ROUTE(app, "/api/sessions/<string>/messages").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_client) {
                crow::response r(503);
                r.body = R"({"error":"session client unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto parsed = parse_session_user_input_request(
                req.body, id, /*allow_worktree=*/true);
            if (!parsed.ok) {
                crow::response r(parsed.status);
                r.body = json{{"error", parsed.error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            // 数据目录迁移期间不接新回合(复制中写会话会丢数据)。
            if (auto rej = reject_if_migrating(req)) return std::move(*rej);
            // 网状子 agent 只接受 agent_* 协作工具的投递(Codex:direct input is not
            // allowed for multi-agent v2 sub-agents)。
            if (deps.session_registry) {
                if (auto target = deps.session_registry->acquire(id);
                    target && target->sm && !target->sm->current_agent_path().empty()) {
                    crow::response r(409);
                    r.body = R"({"error":"direct input is not allowed for mesh swarm sub-agents"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
            }
            // 蜂群模式是会话级状态:随消息提交写入,下一回合起生效。网状树内
            // 仍有运行中的子 agent 时拒绝退出网状(409)。
            if (parsed.swarm_mode && deps.session_registry) {
                std::string swarm_error;
                if (!deps.session_registry->set_swarm_mode(id, *parsed.swarm_mode, &swarm_error)) {
                    crow::response r(swarm_error == "unknown session" ? 404 : 409);
                    r.body = json{{"error", swarm_error}}.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
            }

            bool ok = deps.session_client->send_input(id, parsed.input);
            if (!ok) {
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            json body{{"queued", true}};
            if (!parsed.worktree_path.empty()) {
                body["worktree"] = {
                    {"name", parsed.worktree_name},
                    {"branch", parsed.worktree_branch},
                    {"path", parsed.worktree_path},
                };
            }
            crow::response r(202);
            r.body = body.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/sessions/<string>/messages/retry").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (auto rej = reject_if_migrating(req)) return std::move(*rej);
            auto respond = [&](int status, const json& body) {
                crow::response response(status);
                response.body = body.dump();
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            };
            if (!deps.session_client) {
                return respond(503, {{"error", "session client unavailable"}});
            }
            const auto payload = json::parse(req.body, nullptr, false);
            if (!payload.is_object() || payload.size() != 1 ||
                !payload.contains("expected_user_message_id") ||
                !payload["expected_user_message_id"].is_string()) {
                return respond(400, {{"error", "expected_user_message_id is required"}});
            }
            const auto message_id = payload["expected_user_message_id"].get<std::string>();
            if (message_id.empty() || message_id.size() > 256) {
                return respond(400, {{"error", "invalid expected_user_message_id"}});
            }
            std::string error;
            if (!deps.session_client->retry_last_user_message(id, message_id, error)) {
                return respond(409, {{"error", error}});
            }
            return respond(202, {{"queued", true}, {"user_message_id", message_id}});
        });

        // Soft steer: append structured input to the matching active turn and
        // consume it at the next model boundary.
        CROW_ROUTE(app, "/api/sessions/<string>/turn/steer").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            return handle_turn_input_request(req, id, /*interrupting=*/false);
        });

        // Immediate steer: atomically promise a high-priority replacement turn
        // and abort the matching active turn.
        CROW_ROUTE(app, "/api/sessions/<string>/turn/interrupt").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            return handle_turn_input_request(req, id, /*interrupting=*/true);
        });

        // 插话的「立即发送」(提成优先回合并打断)与「撤回」,只对模型还没读到的插话生效。
        CROW_ROUTE(app, "/api/sessions/<string>/turn/steer/send-now").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            return handle_steer_control_request(req, id, /*send_now=*/true);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/turn/steer/withdraw").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            return handle_steer_control_request(req, id, /*send_now=*/false);
        });

        // Question interjection: resolve the pending AskUserQuestion as
        // "answered by a free-form message" and commit that message as
        // same-turn steering input right after the tool result.
        CROW_ROUTE(app, "/api/sessions/<string>/questions/interject").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            return handle_question_interject_request(req, id);
        });

        // POST /api/sessions/:id/commands: daemon-owned builtin slash command
        // execution. This deliberately bypasses skill expansion and ordinary
        // message submission so `/init` and `/compact` have TUI-equivalent
        // behavior in Desktop/Web.
        CROW_ROUTE(app, "/api/sessions/<string>/commands").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_client) {
                crow::response r(503);
                r.body = R"({"error":"session client unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto parsed = web::parse_builtin_command_request(req.body);
            if (!parsed.ok) {
                crow::response r(parsed.status);
                r.body = web::builtin_command_error_json(parsed).dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            BuiltinCommandRequest cmd;
            cmd.name = std::move(parsed.request.name);
            cmd.args = std::move(parsed.request.args);
            cmd.display_text = std::move(parsed.request.display_text);
            auto result = deps.session_client->execute_builtin_command(id, cmd);
            if (result.status == BuiltinCommandStatus::UnknownSession) {
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (result.status == BuiltinCommandStatus::UnsupportedCommand) {
                crow::response r(400);
                r.body = json{{"error", "unsupported command"}, {"command", cmd.name}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (result.status == BuiltinCommandStatus::Failed) {
                crow::response r(500);
                r.body = json{{"error", result.message.empty() ? "command failed" : result.message}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(202);
            r.body = json{{"queued", true}, {"command", cmd.name}}.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/side-chat/send body {message}: the user sends a
        // message from the side chat to the main session (the side window's
        // "send to main session" action). A running turn reads it at its next
        // step; an idle session starts a new turn. Response {delivery}.
        CROW_ROUTE(app, "/api/sessions/<string>/side-chat/send").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto reply = [&](int status, json body) {
                crow::response r(status);
                r.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };
            if (!deps.session_client) {
                return reply(503, {{"error", "SESSION_CLIENT_UNAVAILABLE"},
                                   {"message", "session client unavailable"}});
            }
            std::string message;
            try {
                const auto body = json::parse(req.body);
                if (body.is_object() && body.contains("message") && body["message"].is_string()) {
                    message = body["message"].get<std::string>();
                }
            } catch (...) {}
            if (message.find_first_not_of(" \t\r\n") == std::string::npos ||
                message.size() > kMaxSideQuestionBytes) {
                return reply(400, {{"error", "INVALID_SIDE_CHAT_SEND"},
                                   {"message", "message must contain 1 to 16000 bytes"}});
            }
            const auto delivery = deps.session_client->send_side_chat_message(id, message);
            if (delivery.delivered()) {
                return reply(200, {{"delivery", side_chat_delivery_name(delivery.status)}});
            }
            if (delivery.status == SideChatDelivery::UnknownSession) {
                return reply(404, {{"error", "UNKNOWN_SESSION"}, {"message", "unknown session"}});
            }
            return reply(503, {{"error", "SIDE_CHAT_SEND_UNAVAILABLE"},
                               {"message", delivery.message}});
        });

        // Optional composer suggestion. It is generated once when a turn completes
        // (SessionRegistry::start_follow_up_prompt) and stored; this route only
        // reads that result and never calls a model, so opening an old session is free.
        CROW_ROUTE(app, "/api/sessions/<string>/follow-up-prompt").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto reply = [&](int status, const json& body) {
                crow::response response(status, body.dump());
                response.add_header("Content-Type", "application/json");
                response.add_header("Cache-Control", "no-store");
                return with_cors(req, std::move(response));
            };
            const auto body = json::parse(req.body, nullptr, false);
            if (!body.is_object() || !body.contains("completion_key") ||
                !body["completion_key"].is_string()) {
                return reply(400, {{"error", "INVALID_COMPLETION_KEY"}});
            }
            const auto key = body["completion_key"].get<std::string>();
            if (key.empty() || key.size() > 256) return reply(400, {{"error", "INVALID_COMPLETION_KEY"}});
            if (!deps.session_registry || !deps.app_config) {
                return reply(503, {{"error", "FOLLOW_UP_UNAVAILABLE"}});
            }
            const auto entry = deps.session_registry->acquire(id);
            if (!entry || !entry->loop || !entry->sm) return reply(404, {{"error", "UNKNOWN_SESSION"}});
            bool enabled = false;
            {
                std::shared_lock<std::shared_mutex> lock(app_config_mu);
                enabled = deps.app_config->web_ui.follow_up_prompts;
            }
            // Settings > General turned predictions off: show nothing.
            if (!enabled) return reply(200, {{"completion_key", key}, {"prompt", ""}});
            try {
                // A turn that just ended may still be generating; wait for it
                // (15 s model budget plus reading), then read the stored result.
                const auto prompt = deps.session_registry->follow_up_prompts().lookup(
                    id, key, std::chrono::seconds(20));
                return reply(200, {{"completion_key", key}, {"prompt", prompt}});
            } catch (const std::exception&) {
                return reply(200, {{"completion_key", key}, {"prompt", ""}});
            }
        });

        // POST /api/sessions/:id/side-question: `/btw` one-turn side question.
        // The registry reads AgentLoop's detached provider-facing snapshot and
        // runs the read-only side chat tool loop. No transcript/event/busy state
        // is mutated by this request.
        CROW_ROUTE(app, "/api/sessions/<string>/side-question").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = json{{"error", "SESSION_REGISTRY_UNAVAILABLE"},
                              {"message", "session registry unavailable"}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::string question;
            try {
                auto body = json::parse(req.body);
                if (!body.is_object() || !body.contains("question") ||
                    !body["question"].is_string()) {
                    crow::response r(400);
                    r.body = json{{"error", "INVALID_SIDE_QUESTION"},
                                  {"message", "question must be a string"}}.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                question = body["question"].get<std::string>();
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", "INVALID_SIDE_QUESTION"},
                              {"message", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto result = deps.session_registry->ask_side_question(id, question);
            int status = 200;
            std::string code;
            switch (result.status) {
            case SideQuestionStatus::Ok:
                break;
            case SideQuestionStatus::InvalidQuestion:
                status = 400;
                code = "INVALID_SIDE_QUESTION";
                break;
            case SideQuestionStatus::UnknownSession:
                status = 404;
                code = "UNKNOWN_SESSION";
                break;
            case SideQuestionStatus::ContextNotReady:
                status = 409;
                code = "SIDE_QUESTION_CONTEXT_NOT_READY";
                break;
            case SideQuestionStatus::ProviderUnavailable:
                status = 503;
                code = "SIDE_QUESTION_PROVIDER_UNAVAILABLE";
                break;
            case SideQuestionStatus::Failed:
                status = 502;
                code = "SIDE_QUESTION_FAILED";
                break;
            }

            crow::response r(status);
            if (result.status == SideQuestionStatus::Ok) {
                r.body = json{{"question", result.question},
                              {"answer", result.answer},
                              {"tools_used", result.tools_used}}.dump();
            } else {
                r.body = json{{"error", code},
                              {"message", result.error.empty()
                                  ? "side question failed"
                                  : result.error}}.dump();
            }
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // PUT /api/sessions/:id/expert body {expert_id,draft_text?}: keep the
        // current conversation and serialize expert capabilities plus an
        // optional composer draft at one worker control boundary.
        CROW_ROUTE(app, "/api/sessions/<string>/expert").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::string expert_id;
            std::optional<std::string> draft_text;
            try {
                auto body = json::parse(req.body);
                if (!body.is_object()) {
                    crow::response r(400);
                    r.body = R"({"error":"body must be an object"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                if (body.contains("expert_id") &&
                    body["expert_id"].is_string()) {
                    expert_id = body["expert_id"].get<std::string>();
                }
                if (body.contains("draft_text")) {
                    if (!body["draft_text"].is_string()) {
                        crow::response r(400);
                        r.body = R"({"error":"draft_text must be a string"})";
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                    draft_text = body["draft_text"].get<std::string>();
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            if (expert_id.empty()) {
                crow::response r(400);
                r.body = R"({"error":"expert_id is required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            ExpertSwitchResult result;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                result = deps.session_registry->switch_expert(
                    id, expert_id, draft_text);
            }
            if (result.status != ExpertSwitchStatus::Accepted || !result.expert) {
                int status = 500;
                if (result.status == ExpertSwitchStatus::UnknownSession) status = 404;
                if (result.status == ExpertSwitchStatus::UnknownExpert) status = 400;
                crow::response r(status);
                r.body = json{{
                    "error",
                    result.error.empty() ? "failed to switch expert" : result.error,
                }}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            json expert_payload =
                expert_definition_to_json(*result.expert, false);
            json payload = expert_payload;
            payload["expert"] = expert_payload;
            payload["accepted"] = true;
            payload["queued"] = result.pending;
            payload["pending"] = result.pending;
            payload["busy"] = result.busy;
            payload["applied"] = result.applied;
            payload["effective_boundary"] = result.effective_boundary;
            payload["control_sequence"] = result.control_sequence;
            payload["receipt"] = {
                {"sequence", result.control_sequence},
                {"expert_id", result.expert->id},
                {"state", result.applied ? "applied" : "queued"},
                {"applied", result.applied},
                {"effective_boundary", result.effective_boundary},
            };
            if (result.draft_text_present) {
                payload["draft_text"] = result.draft_text;
            }
            crow::response r(payload.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // DELETE /api/sessions/:id/expert: clear only the persisted/UI binding.
        // The already-loaded AgentLoop context is intentionally left untouched
        // so this operation never rebuilds prompts or invalidates KV cache.
        CROW_ROUTE(app, "/api/sessions/<string>/expert").methods(crow::HTTPMethod::DELETE)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const ExpertDetachResult result =
                deps.session_registry->detach_expert(id);
            if (result.status != ExpertDetachStatus::Detached) {
                const int status =
                    result.status == ExpertDetachStatus::UnknownSession
                        ? 404
                        : 500;
                crow::response r(status);
                r.body = json{{
                    "error",
                    result.error.empty()
                        ? "failed to detach expert"
                        : result.error,
                }}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(json{
                {"detached", true},
                {"expert_id", ""},
                {"context_retained", result.context_retained},
            }.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // GET /api/sessions/:id/permissions: current active session permission mode.
        CROW_ROUTE(app, "/api/sessions/<string>/permissions").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto mode = deps.session_registry->permission_mode(id);
            if (!mode.has_value()) {
                // 未恢复的会话读磁盘 meta。曾经只查进程 cwd 的项目目录:无项目
                // 会话和其它项目的会话一律 404,前端回退显示「默认权限」,
                // 重启后每个会话看起来都丢了权限设置(运行时其实按 meta 恢复)。
                std::string workspace_hash;
                if (auto w = req.url_params.get("workspace")) workspace_hash = w;
                if (auto meta = find_disk_session_meta(id, workspace_hash)) {
                    auto parsed = parse_permission_mode_name(meta->permission_mode);
                    crow::response r(permission_mode_to_json(parsed.value_or(PermissionMode::Default)).dump());
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            crow::response r(permission_mode_to_json(*mode).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // PUT /api/sessions/:id/permissions body {mode}: switch current session only.
        CROW_ROUTE(app, "/api/sessions/<string>/permissions").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::string mode_name;
            try {
                auto j = json::parse(req.body);
                if (j.contains("mode") && j["mode"].is_string()) {
                    mode_name = j["mode"].get<std::string>();
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto mode = parse_permission_mode_name(mode_name);
            if (!mode.has_value()) {
                crow::response r(400);
                r.body = R"({"error":"invalid permission mode"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!deps.session_registry->set_permission_mode(id, *mode)) {
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            crow::response r(permission_mode_to_json(*mode).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/file-checkpoints/:message_id/restore:
        // restore workspace files to the checkpoint captured for that user turn.
        // This is code-only rewind; conversation history remains intact.
        CROW_ROUTE(app, "/api/sessions/<string>/file-checkpoints/<string>/restore").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id, const std::string& message_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (message_id.empty()) {
                crow::response r(400);
                r.body = R"({"error":"message_id required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto entry = deps.session_registry->acquire(id);
            if (!entry || !entry->sm) {
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (entry->loop && entry->loop->is_busy()) {
                crow::response r(409);
                r.body = R"({"error":"session busy"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!entry->sm->file_checkpoint_can_restore(message_id)) {
                crow::response r(404);
                r.body = R"({"error":"file checkpoint not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            FileCheckpointRestoreResult result;
            try {
                result = entry->sm->rewind_files_to_checkpoint(message_id);
            } catch (const std::exception& e) {
                LOG_ERROR("[web] restore checkpoint " + id + " threw: " + e.what());
                crow::response r(500);
                r.body = json{{"error", std::string("restore failed: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            json resp;
            resp["ok"] = result.ok();
            resp["session_id"] = id;
            resp["message_id"] = message_id;
            resp["files_changed"] = result.files_changed;
            resp["errors"] = result.errors;
            crow::response r(result.ok() ? 200 : 500);
            r.body = resp.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/fork: 把 source session 截止到 at_message_id
        // (含此条)的前缀复制到一个新 session id,新 session 立即可用但不
        // 自动启动 turn。源 session 保持不动。
        // body: {at_message_id: string, title?: string}
        // 200: {session_id, title, forked_from, fork_message_id}
        // 400: at_message_id missing / message_not_found
        // 404: source session 不在 SessionRegistry
        // 500: IO 异常(已自动清理半个文件)
        CROW_ROUTE(app, "/api/sessions/<string>/fork").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::string at_message_id;
            std::string explicit_title;
            // whole=true:复制整个会话(「在分叉会话中发送」),不需要 at_message_id。
            bool whole = false;
            try {
                auto j = json::parse(req.body);
                if (j.contains("at_message_id") && j["at_message_id"].is_string()) {
                    at_message_id = j["at_message_id"].get<std::string>();
                }
                if (j.contains("whole") && j["whole"].is_boolean()) {
                    whole = j["whole"].get<bool>();
                }
                if (j.contains("title") && j["title"].is_string()) {
                    explicit_title = j["title"].get<std::string>();
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (whole) at_message_id.clear();
            if (at_message_id.empty() && !whole) {
                crow::response r(400);
                r.body = R"({"error":"at_message_id required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            if (!deps.session_registry) {
                crow::response r(503);
                r.body = R"({"error":"session registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto entry = deps.session_registry->acquire(id);
            if (!entry || !entry->loop || !entry->sm) {
                crow::response r(404);
                r.body = R"({"error":"unknown session"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            // Fork from the durable human transcript, not the compacted
            // effective model history held by AgentLoop.
            auto messages = entry->sm->load_active_messages();

            auto idx = whole ? std::optional<size_t>{} : find_message_index_by_id(messages, at_message_id);
            if (!whole && !idx.has_value()) {
                crow::response r(400);
                r.body = R"({"error":"message_not_found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            // 点击 assistant 消息:沿用原行为,含被点击的那条。
            // 点击 user 提示词:回退到它之前的状态,提示词本身不进历史,
            // 由前端回填输入框待用户修改后重发。
            const std::string target_role = whole ? std::string{} : messages[*idx].role;
            std::string restored_prompt;
            json restored_composer_content;
            std::vector<AttachmentRecord> restored_attachment_sources;
            std::vector<ChatMessage> retained;
            if (target_role == "user") {
                restored_prompt = fork_restored_prompt_text(messages[*idx]);
                const auto& metadata = messages[*idx].metadata;
                if (metadata.is_object() && metadata.contains("composer_content")) {
                    auto normalized = normalize_composer_content(metadata["composer_content"]);
                    if (!normalized.ok) {
                        crow::response r(400);
                        r.body = json{{"error", normalized.error}}.dump();
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                    // The composer restores its pasted blocks from
                    // restored_composer_content; the plain prompt (and the
                    // new session's input_draft) is the editor text only, so
                    // pasted bodies are neither duplicated in the draft meta
                    // nor typed back into the editor.
                    restored_prompt = std::move(normalized.text);
                    restored_composer_content = std::move(normalized.content);
                    // Validate source records before creating the target session.
                    std::unordered_set<std::string> seen;
                    const auto project_dir = SessionStorage::get_project_dir(entry->cwd);
                    for (const auto& part : restored_composer_content["parts"]) {
                        if (part.value("type", std::string{}) != "attachment") continue;
                        const auto attachment_id = part.value("id", std::string{});
                        if (!seen.insert(attachment_id).second) continue;
                        std::string source_session = id;
                        if (metadata.contains("attachments") && metadata["attachments"].is_array()) {
                            for (const auto& record : metadata["attachments"]) {
                                if (record.is_object() && record.value("id", std::string{}) == attachment_id) {
                                    source_session = record.value("session_id", id);
                                    break;
                                }
                            }
                        }
                        std::string error;
                        auto record = load_attachment(project_dir, source_session, attachment_id, &error);
                        if (!record) {
                            crow::response r(400);
                            r.body = json{{"error", "fork attachment unavailable: " + error}}.dump();
                            r.add_header("Content-Type", "application/json");
                            return with_cors(req, std::move(r));
                        }
                        restored_attachment_sources.push_back(std::move(*record));
                    }
                }
                const auto anchor = resolve_fork_anchor_index(messages, *idx);
                retained = anchor.has_value()
                    ? retained_prefix_before_index(messages, *anchor + 1)
                    : std::vector<ChatMessage>{};
            } else if (whole) {
                retained = whole_fork_prefix(messages);
            } else {
                retained = retained_prefix_before_index(messages, *idx + 1);
            }

            // 组 source meta + sibling 列表用于命名规则
            auto source_meta = entry->sm->load_session_meta(id);
            if (source_meta.id.empty()) source_meta.id = id;
            if (source_meta.title.empty()) {
                // 内存里 title 可能比磁盘新(刚改还没 update_meta)
                source_meta.title = entry->sm->current_title();
            }
            std::string project_dir = SessionStorage::get_project_dir(entry->cwd);
            auto siblings = SessionStorage::list_sessions(project_dir);

            std::string title = compute_fork_title(source_meta, siblings, explicit_title);

            // 写新 session 文件(IO 异常 fork_session_to_new_id 内部已清理)
            std::string new_id;
            try {
                new_id = entry->sm->fork_session_to_new_id(retained, title, id, at_message_id);
            } catch (const std::exception& e) {
                LOG_ERROR("[web] fork " + id + " threw: " + e.what());
                crow::response r(500);
                r.body = json{{"error", std::string("fork failed: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (new_id.empty()) {
                crow::response r(500);
                r.body = R"({"error":"fork failed"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            // 把新 session 装进 registry — 走 resume 路径(磁盘 → 内存)。
            // resume 不会自动启动 turn,符合 spec "不自动启动 turn"。
            json restored_attachments = json::array();
            if (restored_composer_content.is_object()) {
                std::unordered_map<std::string, std::string> attachment_ids;
                std::string error;
                for (const auto& source : restored_attachment_sources) {
                    const auto copied = copy_attachment_to_session(project_dir, new_id, source, error);
                    if (!copied) {
                        crow::response r(500);
                        r.body = json{{"error", "fork attachment copy failed: " + error}}.dump();
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                    attachment_ids.emplace(source.id, copied->id);
                    restored_attachments.push_back(attachment_to_json(*copied));
                }
                for (auto& part : restored_composer_content["parts"]) {
                    if (part.value("type", std::string{}) == "attachment") {
                        part["id"] = attachment_ids.at(part.value("id", std::string{}));
                    }
                }
                if (!resolve_composer_content_attachments(restored_composer_content, restored_attachments, error)) {
                    crow::response r(500);
                    r.body = json{{"error", error}}.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                auto draft_meta = SessionStorage::read_meta(SessionStorage::meta_path(project_dir, new_id));
                draft_meta.input_draft = restored_prompt;
                draft_meta.input_draft_content = restored_composer_content;
                SessionStorage::write_meta(SessionStorage::meta_path(project_dir, new_id), draft_meta);
            }

            SessionOptions resume_opts;
            resume_opts.cwd = entry->cwd;
            resume_opts.no_workspace = entry->no_workspace;
            resume_opts.workspace_hash = entry->no_workspace ? std::string{} : entry->workspace_hash;
            if (!deps.session_registry->resume(new_id, resume_opts)) {
                LOG_WARN("[web] fork: new session " + new_id +
                         " written to disk but registry resume failed");
            }

            json resp;
            resp["session_id"]      = new_id;
            resp["title"]           = title;
            resp["forked_from"]     = id;
            resp["fork_message_id"] = at_message_id;
            resp["fork_anchor_role"] = target_role;
            if (restored_composer_content.is_object()) {
                resp["restored_composer_content"] = restored_composer_content;
                resp["restored_attachments"] = restored_attachments;
            }
            if (!restored_prompt.empty()) {
                resp["restored_prompt"] = restored_prompt;
            }
            resp["workspace_hash"]   = entry->no_workspace ? std::string{} : entry->workspace_hash;
            resp["cwd"]              = entry->no_workspace ? std::string{} : entry->cwd;
            resp["working_cwd"]      = entry->cwd;
            resp["no_workspace"]     = entry->no_workspace;
            crow::response r(resp.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });
    }
} // namespace acecode::web
