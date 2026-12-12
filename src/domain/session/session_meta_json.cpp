#include "llm/message_predicates.hpp"
#include "session_storage.hpp"
#include "archived_session_index.hpp"
#include "inter_agent_message.hpp"
#include "session_load_metrics.hpp"
#include "session_file_reader.hpp"
#include "session_purge_listeners.hpp"
#include "permissions/permissions.hpp"
#include "session_serializer.hpp"
#include "session_title_text.hpp"
#include "task_suggestion_store.hpp"
#include "llm/context_usage.hpp"
#include "utils/atomic_file.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <random>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <functional>
#include <regex>
#include <mutex>
#include <iterator>
#include <string_view>

// SessionMeta 与 meta 文件 JSON 之间的转换。write_meta / read_meta(session_storage.cpp)
// 是这两个函数加上文件读写;侧栏的落盘索引存 meta 原文、用 meta_from_json 解,
// 结果与直接读文件一致。

namespace acecode {

namespace {

std::string normalize_permission_mode_name(std::string mode) {
    if (auto parsed = PermissionManager::parse_mode_name(mode)) {
        return PermissionManager::mode_name(*parsed);
    }
    return "default";
}

std::string normalize_pre_plan_permission_mode_name(std::string mode) {
    if (mode.empty()) return {};
    mode = normalize_permission_mode_name(std::move(mode));
    return mode == "plan" ? std::string{"default"} : mode;
}

bool token_usage_has_values(const TokenUsage& usage) {
    return usage.has_data ||
           usage.prompt_tokens != 0 ||
           usage.completion_tokens != 0 ||
           usage.total_tokens != 0 ||
           usage.cache_read_tokens != 0 ||
           usage.cache_write_tokens != 0 ||
           usage.reasoning_tokens != 0 ||
           usage.context_breakdown.has_data;
}

nlohmann::json token_usage_to_json(const TokenUsage& usage) {
    nlohmann::json value = {
        {"prompt_tokens", usage.prompt_tokens},
        {"completion_tokens", usage.completion_tokens},
        {"total_tokens", usage.total_tokens},
        {"cache_read_tokens", usage.cache_read_tokens},
        {"cache_write_tokens", usage.cache_write_tokens},
        {"reasoning_tokens", usage.reasoning_tokens},
        {"has_data", usage.has_data},
    };
    if (usage.context_breakdown.has_data) {
        value["context_breakdown"] =
            context_usage_breakdown_to_json(usage.context_breakdown);
    }
    return value;
}

TokenUsage token_usage_from_json(const nlohmann::json& j) {
    TokenUsage usage;
    if (!j.is_object()) return usage;
    usage.prompt_tokens = j.value("prompt_tokens", 0);
    usage.completion_tokens = j.value("completion_tokens", 0);
    usage.total_tokens = j.value("total_tokens", 0);
    usage.cache_read_tokens = j.value("cache_read_tokens", 0);
    usage.cache_write_tokens = j.value("cache_write_tokens", 0);
    usage.reasoning_tokens = j.value("reasoning_tokens", 0);
    usage.has_data = j.value("has_data", false);
    if (auto it = j.find("context_breakdown"); it != j.end()) {
        usage.context_breakdown =
            context_usage_breakdown_from_json(*it);
    }
    return usage;
}

} // namespace

nlohmann::json SessionStorage::meta_to_json(const SessionMeta& meta) {
    nlohmann::json j;
    j["id"] = meta.id;
    j["cwd"] = meta.cwd;
    j["created_at"] = meta.created_at;
    j["updated_at"] = meta.updated_at;
    if (!meta.last_user_message_at.empty()) j["last_user_message_at"] = meta.last_user_message_at;
    if (!meta.last_turn_outcome.empty()) j["last_turn_outcome"] = meta.last_turn_outcome;
    j["message_count"] = meta.message_count;
    j["summary"] = meta.summary;
    j["provider"] = meta.provider;
    j["model"] = meta.model;
    if (meta.model_activated_at_ms > 0) j["model_activated_at_ms"] = meta.model_activated_at_ms;
    if (!meta.model_preset.empty()) j["model_preset"] = meta.model_preset;
    if (meta.reasoning_effort.has_value()) {
        j["reasoning_effort"] = *meta.reasoning_effort;
    }
    if (!meta.sampling.empty()) {
        j["sampling"] = model_sampling_options_to_json(meta.sampling);
    }
    if (!meta.title.empty()) j["title"] = meta.title;
    if (!meta.title_source.empty()) j["title_source"] = meta.title_source;
    if (!meta.input_draft.empty()) {
        j["input_draft"] = meta.input_draft;
    }
    if (meta.input_draft_content.is_object()) {
        j["input_draft_content"] = meta.input_draft_content;
    }
    j["permission_mode"] = normalize_permission_mode_name(meta.permission_mode);
    if (!meta.pre_plan_permission_mode.empty()) {
        j["pre_plan_permission_mode"] =
            normalize_pre_plan_permission_mode_name(meta.pre_plan_permission_mode);
    }
    j["turn_count"] = (std::max)(0, meta.turn_count);
    if (token_usage_has_values(meta.last_token_usage)) {
        j["last_token_usage"] = token_usage_to_json(meta.last_token_usage);
    }
    if (token_usage_has_values(meta.session_token_usage)) {
        j["session_token_usage"] = token_usage_to_json(meta.session_token_usage);
    }
    if (!meta.todos.empty()) {
        j["todos"] = todo_items_to_json(meta.todos);
    }
    // fork 元数据:空字符串时省略,保持老 meta 文件 byte-byte 不变。
    if (!meta.forked_from.empty()) {
        j["forked_from"] = meta.forked_from;
    }
    if (!meta.fork_message_id.empty()) {
        j["fork_message_id"] = meta.fork_message_id;
    }
    if (!meta.parent_session_id.empty()) {
        j["parent_session_id"] = meta.parent_session_id;
    }
    if (!meta.expert_id.empty()) {
        j["expert_id"] = meta.expert_id;
        if (!meta.expert_member_id.empty()) {
            j["expert_member_id"] = meta.expert_member_id;
        }
    }
    if (!meta.loop_id.empty()) {
        j["loop_execution"] = {
            {"loop_id", meta.loop_id},
            {"run_id", meta.loop_run_id},
        };
    }
    // worktree 会话状态:inactive 时省略,保持老 meta 文件 byte-byte 不变。
    if (meta.worktree.active()) {
        j["worktree_session"] = {
            {"original_cwd", meta.worktree.original_cwd},
            {"worktree_path", meta.worktree.worktree_path},
            {"worktree_name", meta.worktree.worktree_name},
            {"worktree_branch", meta.worktree.worktree_branch},
            {"original_head_commit", meta.worktree.original_head_commit},
        };
        if (meta.worktree.inherited) j["worktree_session"]["inherited"] = true;
    }
    if (meta.archived) {
        j["archived"] = true;
    }
    if (meta.no_workspace) {
        j["no_workspace"] = true;
    }
    if (!meta.memory_mode.empty()) j["memory_mode"] = meta.memory_mode;
    if (!meta.surface.empty()) j["surface"] = meta.surface;
    if (!meta.advisor.model_name.empty()) {
        j["advisor_model"] = meta.advisor.model_name;
        j["advisor_full_text"] = meta.advisor.full_text;
    }
    if (!meta.swarm_mode.empty() && meta.swarm_mode != "off") j["swarm_mode"] = meta.swarm_mode;
    if (!meta.agent_path.empty()) j["mesh_agent"] = {{"path", meta.agent_path}};
    if (meta.channel_delegate.active()) j["channel_delegate"] = channel_delegate_to_json(meta.channel_delegate);
    return j;
}

SessionMeta SessionStorage::meta_from_json(const nlohmann::json& j, bool* explicitly_empty) {
    if (explicitly_empty) *explicitly_empty = false;
    SessionMeta meta;
    try {
        if (j.contains("id"))            meta.id            = j["id"].get<std::string>();
        if (j.contains("cwd"))           meta.cwd           = j["cwd"].get<std::string>();
        if (j.contains("created_at"))    meta.created_at    = j["created_at"].get<std::string>();
        if (j.contains("updated_at"))    meta.updated_at    = j["updated_at"].get<std::string>();
        if (j.contains("message_count")) meta.message_count = j["message_count"].get<int>();
        if (j.contains("summary"))       meta.summary       = j["summary"].get<std::string>();
        if (j.contains("provider"))      meta.provider      = j["provider"].get<std::string>();
        if (j.contains("model"))         meta.model         = j["model"].get<std::string>();
        meta.model_preset    = j.value("model_preset",    std::string{});
        meta.model_activated_at_ms = j.value("model_activated_at_ms", std::int64_t{0});
        if (j.contains("reasoning_effort") && j["reasoning_effort"].is_string()) {
            meta.reasoning_effort = j["reasoning_effort"].get<std::string>();
        }
        if (j.contains("sampling")) {
            std::string error;
            const auto sampling = parse_model_sampling_overrides(j["sampling"], error);
            if (!sampling) return {};
            meta.sampling = *sampling;
        }
        meta.title           = j.value("title",           std::string{});
        meta.title_source    = j.value("title_source",    std::string{});
        if (!meta.title.empty() && meta.title_source.empty()) {
            meta.title_source = "legacy";
        }
        if (meta.title_source == "generated") {
            meta.title = sanitize_generated_session_title(std::move(meta.title));
            if (meta.title.empty()) meta.title_source.clear();
        }
        meta.input_draft     = j.value("input_draft",     std::string{});
        if (j.contains("input_draft_content") && j["input_draft_content"].is_object()) {
            meta.input_draft_content = j["input_draft_content"];
        }
        meta.permission_mode = normalize_permission_mode_name(
            j.value("permission_mode", std::string{"default"}));
        meta.pre_plan_permission_mode = normalize_pre_plan_permission_mode_name(
            j.value("pre_plan_permission_mode", std::string{}));
        meta.turn_count      = (std::max)(0, j.value("turn_count", 0));
        meta.last_user_message_at = j.value("last_user_message_at", std::string{});
        meta.last_turn_outcome = j.value("last_turn_outcome", std::string{});
        if (j.contains("last_token_usage")) {
            meta.last_token_usage = token_usage_from_json(j["last_token_usage"]);
        }
        if (j.contains("session_token_usage")) {
            meta.session_token_usage = token_usage_from_json(j["session_token_usage"]);
        }
        if (j.contains("todos")) {
            meta.todos = todo_items_from_json(j["todos"]);
        }
        meta.forked_from     = j.value("forked_from",     std::string{});
        meta.fork_message_id = j.value("fork_message_id", std::string{});
        meta.parent_session_id = j.value("parent_session_id", std::string{});
        meta.expert_id = j.value("expert_id", std::string{});
        meta.expert_member_id = j.value("expert_member_id", std::string{});
        if (j.contains("loop_execution") && j["loop_execution"].is_object()) {
            const auto& loop = j["loop_execution"];
            meta.loop_id = loop.value("loop_id", std::string{});
            meta.loop_run_id = loop.value("run_id", std::string{});
        }
        if (j.contains("worktree_session") && j["worktree_session"].is_object()) {
            const auto& wt = j["worktree_session"];
            meta.worktree.original_cwd  = wt.value("original_cwd",  std::string{});
            meta.worktree.worktree_path = wt.value("worktree_path", std::string{});
            meta.worktree.worktree_name = wt.value("worktree_name", std::string{});
            meta.worktree.worktree_branch = wt.value("worktree_branch", std::string{});
            meta.worktree.original_head_commit =
                wt.value("original_head_commit", std::string{});
            meta.worktree.inherited = wt.value("inherited", false);
        }
        meta.archived        = j.value("archived",        false);
        meta.no_workspace    = j.value("no_workspace",    false);
        meta.memory_mode     = j.value("memory_mode",     std::string{});
        meta.surface         = j.value("surface",         std::string{});
        if (j.contains("advisor_model") && j["advisor_model"].is_string()) {
            meta.advisor.model_name = j["advisor_model"].get<std::string>();
            meta.advisor.full_text = j.contains("advisor_full_text") && j["advisor_full_text"] == true;
        }
        meta.swarm_mode      = j.value("swarm_mode",      std::string{});
        if (j.contains("mesh_agent") && j["mesh_agent"].is_object()) {
            meta.agent_path = j["mesh_agent"].value("path", std::string{});
        }
        if (j.contains("channel_delegate")) meta.channel_delegate = channel_delegate_from_json(j["channel_delegate"]);
        if (explicitly_empty) {
            const auto count = j.find("message_count");
            *explicitly_empty = count != j.end() && count->is_number_integer() && *count == 0;
        }
    } catch (...) {
        // Return empty meta on parse failure
    }
    return meta;
}

} // namespace acecode
