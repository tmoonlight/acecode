#include "session_trajectory_requests.hpp"

#include "utils/sha1.hpp"

#include <algorithm>
#include <utility>

namespace acecode {
namespace {

constexpr const char* kEncodingKey = "request_encoding";
constexpr const char* kBaseKey = "messages_base";
constexpr const char* kBaseSequenceKey = "messages_base_seq";
constexpr const char* kTotalKey = "messages_total";
constexpr const char* kToolsHashKey = "tools_hash";
constexpr const char* kOmittedKey = "request_bodies_omitted";

// 还原不出来的消息用占位对象顶住位置。后面的记录按「前 N 条相同」引用它时,
// 位置不能错位,否则会悄悄拼出一份不存在的请求。
TrajectoryRequestHydrator::Json missing_message() {
    static const auto placeholder = std::make_shared<const nlohmann::json>(
        nlohmann::json{{"role", "unknown"}, {"content", ""}, {"missing", true}});
    return placeholder;
}

bool is_prompt_message(const nlohmann::json& message) {
    if (!message.is_object()) return false;
    const auto role = message.find("role");
    if (role == message.end() || !role->is_string()) return false;
    const auto& name = role->get_ref<const std::string&>();
    return name == "system" || name == "developer";
}

// prompt_only 模式下,非系统消息的正文不留,只用这个对象占住位置。
TrajectoryRequestHydrator::Json body_not_kept() {
    static const auto placeholder = std::make_shared<const nlohmann::json>(
        nlohmann::json{{"role", "other"}});
    return placeholder;
}

std::uint64_t unsigned_field(const nlohmann::json& payload, const char* key) {
    const auto found = payload.find(key);
    if (found == payload.end()) return 0;
    if (found->is_number_unsigned()) return found->get<std::uint64_t>();
    if (found->is_number_integer()) {
        const auto value = found->get<std::int64_t>();
        return value > 0 ? static_cast<std::uint64_t>(value) : 0;
    }
    return 0;
}

} // namespace

std::string trajectory_content_hash(const std::string& text) {
    // 80 位足够在单个会话里区分消息;SHA-1 的输出跨平台稳定。
    return sha1_hex(text).substr(0, 20);
}

TrajectoryRequestEncoder::Prepared TrajectoryRequestEncoder::prepare(
    nlohmann::json head,
    const std::vector<std::string>& messages,
    const std::string& tools) const {
    Prepared prepared;
    prepared.request_hashes.reserve(messages.size());
    for (const auto& message : messages) {
        prepared.request_hashes.push_back(trajectory_content_hash(message));
    }

    std::size_t base = 0;
    if (previous_sequence_ != 0) {
        const std::size_t limit =
            std::min(previous_request_.size(), prepared.request_hashes.size());
        while (base < limit &&
               previous_request_[base] == prepared.request_hashes[base]) {
            ++base;
        }
    }

    nlohmann::json encoded = nlohmann::json::array();
    std::unordered_set<std::string> fresh;
    for (std::size_t index = base; index < messages.size(); ++index) {
        const std::string& hash = prepared.request_hashes[index];
        if (seen_messages_.count(hash) || fresh.count(hash)) {
            encoded.push_back(hash);
            continue;
        }
        nlohmann::json message =
            nlohmann::json::parse(messages[index], nullptr, false);
        if (!message.is_object()) {
            message = nlohmann::json{{"role", "unknown"}, {"content", ""}};
        }
        message[kTrajectoryMessageHashKey] = hash;
        encoded.push_back(std::move(message));
        fresh.insert(hash);
        prepared.new_message_hashes.push_back(hash);
    }

    if (!head.is_object()) head = nlohmann::json::object();
    head[kEncodingKey] = kTrajectoryRequestEncoding;
    head[kTotalKey] = messages.size();
    head[kBaseKey] = base;
    head[kBaseSequenceKey] = base > 0 ? previous_sequence_ : 0;
    head["messages"] = std::move(encoded);
    if (!tools.empty()) {
        prepared.tools_hash = trajectory_content_hash(tools);
        head[kToolsHashKey] = prepared.tools_hash;
        if (!seen_tools_.count(prepared.tools_hash)) {
            nlohmann::json parsed = nlohmann::json::parse(tools, nullptr, false);
            head["tools"] = parsed.is_array()
                ? std::move(parsed)
                : nlohmann::json::array();
        }
    }
    prepared.payload = std::move(head);
    return prepared;
}

void TrajectoryRequestEncoder::commit(Prepared&& prepared,
                                      std::uint64_t sequence) {
    for (auto& hash : prepared.new_message_hashes) {
        seen_messages_.insert(std::move(hash));
    }
    if (!prepared.tools_hash.empty()) {
        seen_tools_.insert(std::move(prepared.tools_hash));
    }
    previous_request_ = std::move(prepared.request_hashes);
    previous_sequence_ = sequence;
}

nlohmann::json TrajectoryRequestEncoder::omitted(nlohmann::json head,
                                                 std::size_t messages_total) {
    if (!head.is_object()) head = nlohmann::json::object();
    head[kEncodingKey] = kTrajectoryRequestEncoding;
    head[kTotalKey] = messages_total;
    head[kOmittedKey] = true;
    return head;
}

void TrajectoryRequestEncoder::reset() {
    seen_messages_.clear();
    seen_tools_.clear();
    previous_request_.clear();
    previous_sequence_ = 0;
}

bool TrajectoryRequestHydrator::is_request(
    const SessionTrajectoryRecord& record) {
    return record.type == kTrajectoryRequestType && record.payload.is_object();
}

bool TrajectoryRequestHydrator::is_encoded(const nlohmann::json& payload) {
    return payload.is_object() && payload.contains(kEncodingKey);
}

TrajectoryRequestHydrator::Json TrajectoryRequestHydrator::store(
    nlohmann::json message) const {
    if (prompt_only_ && !is_prompt_message(message)) return body_not_kept();
    return std::make_shared<const nlohmann::json>(std::move(message));
}

void TrajectoryRequestHydrator::observe(const SessionTrajectoryRecord& record) {
    if (!is_request(record)) return;
    SessionTrajectoryRecord copy = record;
    consume(copy);
}

void TrajectoryRequestHydrator::consume(SessionTrajectoryRecord& record) {
    if (!is_request(record)) return;
    auto& payload = record.payload;
    const bool encoded = is_encoded(payload);
    const auto base = static_cast<std::size_t>(unsigned_field(payload, kBaseKey));
    const auto base_sequence = unsigned_field(payload, kBaseSequenceKey);
    const auto total = static_cast<std::size_t>(unsigned_field(payload, kTotalKey));
    std::string tools_hash;
    if (const auto found = payload.find(kToolsHashKey);
        found != payload.end() && found->is_string()) {
        tools_hash = found->get<std::string>();
    }
    nlohmann::json messages = nlohmann::json::array();
    if (const auto found = payload.find("messages"); found != payload.end()) {
        if (found->is_array()) messages = std::move(*found);
        payload.erase(found);
    }
    Json tools;
    if (const auto found = payload.find("tools"); found != payload.end()) {
        if (found->is_array()) {
            tools = std::make_shared<const nlohmann::json>(std::move(*found));
        }
        payload.erase(found);
    }

    Snapshot next;
    if (!encoded) {
        // 旧格式:每条记录自带全量,不依赖前面的记录。
        next.messages.reserve(messages.size());
        for (auto& message : messages) {
            next.messages.push_back(store(std::move(message)));
        }
        next.messages_total = next.messages.size();
        next.tools = std::move(tools);
        current_ = std::move(next);
        current_sequence_ = record.sequence;
        return;
    }

    if (payload.contains(kOmittedKey)) {
        // 超过体积上限后的记录不带内容。沿用上一次请求的内容并标成不完整,
        // 页面上才不会凭空多出一行「系统提示变了」。
        next = current_;
        next.messages_total = total;
        next.incomplete = true;
        current_ = std::move(next);
        current_sequence_ = record.sequence;
        return;
    }

    if (base > 0) {
        const bool resolvable = current_sequence_ != 0 &&
            base_sequence == current_sequence_ &&
            base <= current_.messages.size();
        if (resolvable) {
            next.messages.assign(
                current_.messages.begin(),
                current_.messages.begin() + static_cast<std::ptrdiff_t>(base));
            next.incomplete = current_.incomplete;
        } else {
            next.messages.assign(base, missing_message());
            next.incomplete = true;
        }
    }
    for (auto& element : messages) {
        if (element.is_string()) {
            const auto found =
                messages_.find(element.get_ref<const std::string&>());
            if (found == messages_.end()) {
                next.messages.push_back(missing_message());
                next.incomplete = true;
            } else {
                next.messages.push_back(found->second);
            }
            continue;
        }
        if (!element.is_object()) {
            next.messages.push_back(missing_message());
            next.incomplete = true;
            continue;
        }
        std::string hash;
        if (const auto tag = element.find(kTrajectoryMessageHashKey);
            tag != element.end()) {
            if (tag->is_string()) hash = tag->get<std::string>();
            element.erase(tag);
        }
        auto stored = store(std::move(element));
        if (!hash.empty()) messages_[hash] = stored;
        next.messages.push_back(std::move(stored));
    }
    next.messages_total = std::max(next.messages.size(), total);
    if (next.messages_total != next.messages.size()) next.incomplete = true;

    if (tools) {
        if (!tools_hash.empty()) tools_[tools_hash] = tools;
        next.tools = std::move(tools);
    } else if (!tools_hash.empty()) {
        const auto found = tools_.find(tools_hash);
        if (found == tools_.end()) {
            next.incomplete = true;
        } else {
            next.tools = found->second;
        }
    }

    current_ = std::move(next);
    current_sequence_ = record.sequence;
}

TrajectoryRequestHydrator::Snapshot TrajectoryRequestHydrator::prompt_only(
    const Snapshot& snapshot) {
    Snapshot filtered;
    filtered.tools = snapshot.tools;
    filtered.messages_total = snapshot.messages_total;
    filtered.incomplete = snapshot.incomplete;
    for (const auto& message : snapshot.messages) {
        if (message && is_prompt_message(*message)) {
            filtered.messages.push_back(message);
        }
    }
    return filtered;
}

nlohmann::json TrajectoryRequestHydrator::strip_encoding(
    nlohmann::json payload) {
    if (!payload.is_object()) return nlohmann::json::object();
    payload.erase(kEncodingKey);
    payload.erase(kBaseKey);
    payload.erase(kBaseSequenceKey);
    payload.erase(kTotalKey);
    payload.erase(kToolsHashKey);
    return payload;
}

nlohmann::json TrajectoryRequestHydrator::hydrate(nlohmann::json payload,
                                                  const Snapshot& snapshot) {
    payload = strip_encoding(std::move(payload));

    nlohmann::json messages = nlohmann::json::array();
    for (const auto& message : snapshot.messages) {
        if (message) messages.push_back(*message);
    }
    payload["messages"] = std::move(messages);
    payload[kTotalKey] = snapshot.messages_total;
    payload["tools"] = snapshot.tools ? *snapshot.tools : nlohmann::json::array();
    if (snapshot.incomplete) payload["request_incomplete"] = true;
    return payload;
}

} // namespace acecode
