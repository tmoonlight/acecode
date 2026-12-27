// SessionRegistry 里和会话历史有关的两件事:resume 时把持久化消息装回 AgentLoop,
// 以及「编辑并重发」时截断记录。单独成文件让 session_registry.cpp 保持在行数基线内。
#include "session_registry.hpp"

#include "session/compact_checkpoint.hpp"
#include "session/failed_turn_images.hpp"
#include "session/request_context_record.hpp"
#include "session/session_rewind.hpp"
#include "session/tool_result_storage.hpp"
#include "session/turn_timing.hpp"
#include "tool/background_tasks.hpp"
#include "tool/file_state_restore.hpp"
#include "tool/mtime_tracker.hpp"
#include "utils/logger.hpp"

#include <exception>
#include <optional>
#include <utility>

namespace acecode {

namespace {

bool is_llm_role(const std::string& role) {
    return role == "user" || role == "assistant" ||
           role == "system" || role == "tool";
}

bool is_transcript_only_message(const ChatMessage& msg) {
    return msg.metadata.is_object() &&
           msg.metadata.value("transcript_only", false);
}

std::optional<std::pair<std::size_t, CompactCheckpoint>>
latest_valid_compact_checkpoint(const std::vector<ChatMessage>& messages) {
    for (std::size_t i = messages.size(); i > 0; --i) {
        auto checkpoint = decode_compact_checkpoint(messages[i - 1]);
        if (checkpoint.has_value()) {
            return std::make_pair(i - 1, std::move(*checkpoint));
        }
    }
    return std::nullopt;
}

void append_model_messages_to_loop(AgentLoop& loop,
                                   const std::vector<ChatMessage>& messages,
                                   const FailedTurnImages& failed_images) {
    for (std::size_t i = 0; i < messages.size(); ++i) {
        const auto& msg = messages[i];
        if (is_request_context_metadata(msg) && !is_request_context_record(msg)) continue;
        if (is_file_checkpoint_message(msg)) continue;
        if (is_content_replacement_message(msg)) continue;
        if (is_turn_timing_message(msg)) continue;
        if (is_compact_checkpoint_message(msg)) continue;

        const bool is_shell_user =
            (msg.role == "user" && !msg.content.empty() && msg.content[0] == '!');
        const bool next_is_result =
            (i + 1 < messages.size() && messages[i + 1].role == "tool_result");
        if (is_shell_user && next_is_result) {
            loop.inject_shell_turn(msg.content.substr(1),
                                   messages[i + 1].content,
                                   "",
                                   0);
            ++i;
            continue;
        }

        if (!is_llm_role(msg.role) || is_transcript_only_message(msg)) continue;
        if (failed_images.excludes(msg)) {
            auto copy = msg;
            failed_images.omit_from(copy);
            loop.push_message(copy);
        } else {
            loop.push_message(msg);
        }
    }
}

} // namespace

void SessionRegistry::restore_loop_history(
    SessionEntry& entry,
    const std::vector<ChatMessage>& messages) const {
    if (!entry.loop) return;
    restore_file_tool_state_from_messages(messages, entry.loop->cwd());
    entry.loop->clear_messages();

    const FailedTurnImages failed_images(messages);
    if (auto checkpoint = latest_valid_compact_checkpoint(messages)) {
        append_model_messages_to_loop(*entry.loop, checkpoint->second.replacement_history, failed_images);
        if (checkpoint->first + 1 < messages.size()) {
            std::vector<ChatMessage> suffix(
                messages.begin() + static_cast<std::ptrdiff_t>(checkpoint->first + 1),
                messages.end());
            append_model_messages_to_loop(*entry.loop, suffix, failed_images);
        }
    } else {
        append_model_messages_to_loop(*entry.loop, messages, failed_images);
    }
}

SessionRegistry::PendingEditedMessage SessionRegistry::submit_edited_message(
    const std::string& id, const EditedMessageRequest& request) {
    PendingEditedMessage pending;
    pending.result = std::make_shared<EditedMessageResult>();
    const auto entry = acquire(id);
    if (!entry || !entry->loop || !entry->sm) {
        *pending.result = {EditedMessageStatus::UnknownSession, "unknown session", {}};
        return pending;
    }
    // 网状子 agent 不在后台任务登记表里,停不掉;还有在跑的就按忙处理,否则它们的回信会送进
    // 已经不认识它们的对话。判据与「退出网状模式」相同。
    SwarmModeGuard mesh_guard;
    {
        std::lock_guard<std::mutex> lock(swarm_guard_mu_);
        mesh_guard = swarm_guard_;
    }
    if (mesh_guard && swarm_mode(id) == SwarmMode::Mesh) {
        if (auto running = mesh_guard(id, SwarmMode::Mesh, SwarmMode::Off); !running.empty()) {
            *pending.result = {EditedMessageStatus::Busy, std::move(running), {}};
            return pending;
        }
    }
    pending.receipt = entry->loop->submit_after(
        [ref = lifetime_.ref(*this), weak = std::weak_ptr<SessionEntry>(entry),
         result = pending.result, message_id = request.user_message_id,
         restore_files = request.restore_files] {
            const auto live = weak.lock();
            if (!live) return false;
            bool removed = false;
            ref.with([&removed, &live, &result, &message_id, restore_files](SessionRegistry& registry) {
                removed = registry.remove_from_user_message(*live, message_id, restore_files, *result);
            });
            return removed;
        },
        request.input);
    if (!pending.receipt.accepted) {
        *pending.result = {EditedMessageStatus::Busy, "session has active or queued work", {}};
    }
    return pending;
}

bool SessionRegistry::remove_from_user_message(
    SessionEntry& entry, const std::string& user_message_id, bool restore_files,
    EditedMessageResult& result) const {
    // 以落盘的完整记录为准:压缩之后内存里的模型历史可能已经没有这条消息。
    const auto messages = entry.sm->load_active_messages();
    const auto index = last_editable_user_message_index(messages);
    if (!index || messages[*index].uuid != user_message_id) {
        result = {EditedMessageStatus::NotLatest, "this is no longer the latest user message", {}};
        return false;
    }

    // 文件先还原:检查点属于要移除的这条消息,记录一截断就没有了。
    if (restore_files) {
        auto restored = entry.sm->rewind_files_to_checkpoint(user_message_id);
        result.files_changed = std::move(restored.files_changed);
        if (!restored.ok()) {
            result.status = EditedMessageStatus::FilesNotRestored;
            for (const auto& error : restored.errors) {
                if (!result.message.empty()) result.message += "; ";
                result.message += error;
            }
            return false;
        }
    }

    const auto retained = retained_prefix_before_index(messages, *index);
    try {
        if (!entry.sm->replace_active_messages(retained)) {
            result = {EditedMessageStatus::Failed, "failed to rewrite the session transcript",
                      std::move(result.files_changed)};
            return false;
        }
    } catch (const std::exception& error) {
        LOG_ERROR("[registry] edit message in " + entry.id + " failed: " + error.what());
        result = {EditedMessageStatus::Failed, error.what(), std::move(result.files_changed)};
        return false;
    }

    restore_loop_history(entry, retained);
    // 「文件未变」占位指向的读取结果可能就在被移除的内容里,再读必须拿到真实内容。
    MtimeTracker::instance().clear_read_observations();
    entry.loop->events().emit(SessionEventKind::TranscriptRewound,
                              nlohmann::json{{"user_message_id", user_message_id}});

    // 被移除的那段对话启动的后台命令 / 子代理:停掉,也不再把结果送进不认识它们的对话。
    for (const auto& task_id : background_task_ids_started_after(messages, *index)) {
        entry.loop->background_tasks().discard(task_id);
    }
    if (auto todos = todos_after_removal(messages, *index)) {
        const auto payload = todo_payload_to_json(entry.id, *todos);
        entry.sm->set_todos(std::move(*todos));
        entry.loop->events().emit(SessionEventKind::TodoUpdated, payload);
    }
    if (!last_editable_user_message_index(retained) && entry.sm->forget_generated_session_title()) {
        entry.loop->events().emit(SessionEventKind::SessionUpdated, nlohmann::json{
            {"session_id", entry.id}, {"workspace_hash", entry.workspace_hash}, {"cwd", entry.cwd},
            {"title", entry.sm->current_title()}, {"title_source", entry.sm->current_title_source()}});
    }
    LOG_INFO("[registry] edited message in " + entry.id + ": removed " +
             std::to_string(messages.size() - *index) + " records");
    result.status = EditedMessageStatus::Accepted;
    return true;
}

} // namespace acecode
