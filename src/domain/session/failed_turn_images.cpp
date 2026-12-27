#include "failed_turn_images.hpp"

#include "turn_timing.hpp"

#include <algorithm>

namespace acecode {
namespace {

bool image_attachment(const nlohmann::json& attachment) {
    return attachment.is_object() && attachment.contains("kind") && attachment["kind"] == "image";
}

bool image_part(const nlohmann::json& part) {
    if (!part.is_object() || !part.contains("type")) return false;
    // A previous overflow repair may have converted an image into a file reference.
    return part["type"] == "image" ||
        (part["type"] == "file" && part.contains("attachment") && image_attachment(part["attachment"]));
}

} // namespace

FailedTurnImages::FailedTurnImages(const std::vector<ChatMessage>& transcript) {
    for (const auto& row : transcript) {
        if (row.role != "system" || !row.metadata.contains("turn_timing")) continue;
        const auto& value = row.metadata["turn_timing"];
        if (!value.contains("user_message_uuid") || !value["user_message_uuid"].is_string() ||
            !value.contains("status") || !value["status"].is_string()) continue;
        const auto timing = decode_turn_timing(value);
        if (!timing) continue;
        if (timing->status == "error") failed_.insert(timing->user_message_uuid);
        else if (timing->status == "completed") failed_.erase(timing->user_message_uuid);
    }
}

FailedTurnImages::FailedTurnImages(const std::string& failed_turn_id) {
    if (!failed_turn_id.empty()) failed_.insert(failed_turn_id);
}

bool FailedTurnImages::excludes(const ChatMessage& message) const {
    if (failed_.empty() || message.role != "user") return false;
    if (failed_.count(message.uuid)) return true;
    // 插话有自己的 uuid，但与发起消息共享回合结果。
    const auto& meta = message.metadata;
    return meta.contains("turn_steer") && meta["turn_steer"] == true &&
           meta.contains("turn_id") && meta["turn_id"].is_string() &&
           failed_.count(meta["turn_id"].get_ref<const std::string&>());
}

void FailedTurnImages::omit_from(ChatMessage& message) const {
    auto& parts = message.content_parts;
    if (!excludes(message) || !parts.is_array()) return;
    const auto end = std::remove_if(parts.begin(), parts.end(), image_part);
    if (end == parts.end()) return;
    parts.erase(end, parts.end());
    auto attachments = message.metadata.find("attachments");
    if (attachments != message.metadata.end() && attachments->is_array()) {
        attachments->erase(std::remove_if(attachments->begin(), attachments->end(), image_attachment),
                           attachments->end());
        if (attachments->empty()) message.metadata.erase(attachments);
    }
    // 纯图片失败后不能遗留空 user 消息，否则部分上游下一轮仍会拒绝。
    const bool empty = std::all_of(parts.begin(), parts.end(), [](const nlohmann::json& part) {
        return part.contains("type") && part["type"] == "text" && part.contains("text") &&
               part["text"].is_string() &&
               part["text"].get_ref<const std::string&>().find_first_not_of(" \r\n\t") == std::string::npos;
    });
    if (empty) {
        parts.clear();
        if (message.content.find_first_not_of(" \r\n\t") == std::string::npos) {
            message.content = "[Image omitted after a failed request]";
        }
    }
}

} // namespace acecode
