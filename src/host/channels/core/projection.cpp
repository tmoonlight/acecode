#include "projection.hpp"

#include "channels/core/commands.hpp"
#include "channels/core/paging.hpp"
#include "remote_control/rc_session_navigation.hpp"
#include "remote_control/channel_session_events.hpp"
#include "session/attachment_store.hpp"
#include "session/output_attachments.hpp"
#include "session/session_storage.hpp"
#include "image/channel_image.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>

namespace acecode::channels::core {
namespace {

constexpr std::size_t kMaxClosedPermissions = 256;

// path 必须在 root 之下(规范化后逐段比较,Windows 不区分大小写)。
bool path_inside(const std::filesystem::path& path, const std::filesystem::path& root) {
    std::error_code ec;
    const auto resolved = std::filesystem::weakly_canonical(path, ec);
    if (ec) return false;
    const auto base = std::filesystem::weakly_canonical(root, ec);
    if (ec || resolved == base) return false;
    auto p = resolved.begin();
    for (auto r = base.begin(); r != base.end(); ++r, ++p) {
        if (p == resolved.end()) return false;
#ifdef _WIN32
        if (_wcsicmp(p->c_str(), r->c_str()) != 0) return false;
#else
        if (*p != *r) return false;
#endif
    }
    return true;
}

// 把出站消息交给当前传输层。附件必须按 id 重新解析,并确认文件仍在该会话自己的
// 附件目录里 —— 绝不信任模型给出的路径。
class ImSender final : public rc::OutboundSender {
public:
    ImSender(im::Address address, std::string session_id, std::string cwd, std::shared_ptr<TransportSlot> slot,
             ImageServices images)
        : address_(std::move(address)), session_id_(std::move(session_id)), cwd_(std::move(cwd)),
          slot_(std::move(slot)), images_(std::move(images)) {}

    bool send(const rc::OutboundMessage& msg, std::string* error) override {
        // 在 hub 的投递线程上执行:任何异常都只算这一条失败,不能让线程退出。
        try {
            return send_unchecked(msg, error);
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return false;
        }
    }

private:
    bool send_unchecked(const rc::OutboundMessage& msg, std::string* error) {
        const auto transport = slot_->get();
        if (!transport) {
            if (error) *error = "通道未连接";
            return false;
        }
        nlohmann::json context = nlohmann::json::object();
        if (!msg.in_reply_to.empty()) {
            try {
                context = nlohmann::json::parse(msg.in_reply_to);
            } catch (...) {
            }
        }
        im::SendResult result;
        const auto caps = transport->capabilities();
        const auto& payload = msg.payload;
        if (msg.type == rc::kStreamDeltaType) {
            if (!caps.text_stream) return true;
            const auto stream_id = payload.value("stream_id", std::string{});
            if (stream_id != stream_id_) {
                stream_id_ = stream_id;
                stream_seq_ = 0;
            }
            transport->stream_delta(address_, {{"stream_id", stream_id},
                                               {"seq", ++stream_seq_},
                                               {"offset", payload.value("offset", static_cast<std::size_t>(0))},
                                               {"text", msg.text},
                                               {"reply_context", context}});
            return true;
        }
        if (msg.type == "stream_discard") {
            if (caps.text_stream) transport->stream_discard(address_, payload);
            return true;
        }
        if (msg.type == "figure") {
            const auto card = figure_card(msg, caps);
            if (card.is_object()) result = transport->send_card(address_, card, context);
            else if (msg.text.empty()) return true;
            else result = transport->send_text(address_, with_session_tag(caps, msg.text, session_id_), context);
        } else if (msg.type == "card" || msg.type == "card_update") {
            const auto type = payload.value("type", std::string{});
            const auto send = [&](const nlohmann::json& frame) {
                return msg.type == "card" ? transport->send_card(address_, frame, context)
                                          : transport->update_card(address_, frame);
            };
            if (caps.supports_card(type)) {
                result = send(payload);
            } else if (im::is_split_question_card(type) && caps.supports_card("question")) {
                auto legacy = payload;
                legacy["type"] = "question";
                result = send(legacy);
            } else if (msg.text.empty()) {
                return true;  // 状态变化没有对应的文字:没有卡片能力的平台什么都不收
            } else {
                result = transport->send_text(address_, with_session_tag(caps, msg.text, session_id_), context);
            }
        } else if (msg.type == "notice" && caps.supports_card("notice")) {
            const bool error = payload.is_object() && payload.value("error", false);
            result = transport->send_card(address_, notice_card(msg.text, error), context);
        } else if (msg.type == "file" && msg.attachment.is_object()) {
            const auto id = msg.attachment.value("id", std::string{});
            const auto project = SessionStorage::get_project_dir(cwd_);
            std::string load_error;
            const auto record = load_attachment(project, session_id_, id, &load_error);
            if (!record) {
                if (error) *error = load_error.empty() ? "附件不存在" : load_error;
                return false;
            }
            const auto root = path_from_utf8(project) / "attachments" / session_id_;
            if (!path_inside(path_from_utf8(record->path), root)) {
                if (error) *error = "附件不在会话附件目录内";
                return false;
            }
            const auto card = attachment_card(*record, caps, payload);
            if (card.is_object()) {
                result = transport->send_card(address_, card, context);
            } else {
                result = transport->send_file(address_, path_from_utf8(record->path), record->name, record->mime_type,
                                              context);
            }
        } else if (msg.type == "assistant_message" && payload.is_object() && payload.contains("stream_id")) {
            result = transport->send_stream_final(address_, with_session_tag(caps, msg.text, session_id_), context,
                                                  payload.value("stream_id", std::string{}));
        } else {
            result = transport->send_text(address_, with_session_tag(caps, msg.text, session_id_), context);
        }
        if (!result.ok()) {
            if (error) *error = result.error;
            return false;
        }
        return true;
    }

    im::Address address_;
    std::string session_id_, cwd_;
    std::shared_ptr<TransportSlot> slot_;
    ImageServices images_;
    std::size_t image_limit(const im::Capabilities& caps) const {
        std::size_t limit =
            images_.max_base64_bytes ? images_.max_base64_bytes() : image::kDefaultChannelImageBase64Bytes;
        if (caps.max_image_base64_bytes > 0) limit = std::min(limit, caps.max_image_base64_bytes);
        return limit;
    }

    // 回复里的图:画成 PNG、压到上限以内,做成 image 卡片。画不出来或压不下去返回 null(发兜底文字)。
    nlohmann::json figure_card(const rc::OutboundMessage& msg, const im::Capabilities& caps) const {
        if (!caps.supports_card("image") || !images_.render_figure || !msg.payload.is_object()) return nullptr;
        const auto kind = msg.payload.value("kind", std::string{});
        const auto index = msg.payload.value("index", 0);
        const auto rendered = images_.render_figure(kind, msg.payload.value("source", std::string{}));
        if (!rendered.ok) {
            LOG_WARN("[channels] figure " + std::to_string(index) + " (" + kind + ") not rendered: " + rendered.error);
            return nullptr;
        }
        image::ChannelImageOptions options;
        options.max_base64_bytes = image_limit(caps);
        options.trim_border = true;
        options.scale_hint = rendered.scale;
        const auto fitted = image::fit_image_for_channel(rendered.png, "image/png", options);
        if (!fitted.ok) {
            LOG_WARN("[channels] figure " + std::to_string(index) + " too large: rendered " +
                     std::to_string(rendered.png.size()) + " bytes, limit " + std::to_string(options.max_base64_bytes) +
                     " base64 bytes (" + fitted.error + ")");
            return nullptr;
        }
        LOG_INFO("[channels] figure " + std::to_string(index) + " (" + kind + ") sent as " + fitted.mime_type + " " +
                 std::to_string(fitted.width) + "x" + std::to_string(fitted.height) + ", " +
                 std::to_string(fitted.bytes.size()) + " bytes via " + fitted.step);
        ImageCardFields fields;
        fields.kind = kind;
        fields.data_base64 = base64_encode(fitted.bytes);
        fields.mime_type = fitted.mime_type;
        fields.width = fitted.width;
        fields.height = fitted.height;
        fields.bytes = fitted.bytes.size();
        fields.index = index;
        fields.stream_id = msg.payload.value("stream_id", std::string{});
        fields.name = "figure-" + std::to_string(index) + (fitted.mime_type == "image/jpeg" ? ".jpg" : ".png");
        return image_card(fields, msg.text);
    }

    // 工具结果或回复里的图片:插件能收图片时以 base64 发,压不到上限以内就照旧发文件路径。
    // 来自工具结果(payload 里 source = tool)的标成 AI 查看过 / 生成的图,带工具名。
    nlohmann::json attachment_card(const AttachmentRecord& record, const im::Capabilities& caps,
                                   const nlohmann::json& payload) const {
        if (!caps.supports_card("image") || record.mime_type.rfind("image/", 0) != 0) return nullptr;
        std::error_code ec;
        const auto size = std::filesystem::file_size(path_from_utf8(record.path), ec);
        if (ec || size > 64u * 1024u * 1024u) return nullptr;
        std::ifstream in(path_from_utf8(record.path), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        image::ChannelImageOptions options;
        options.max_base64_bytes = image_limit(caps);
        const auto fitted = image::fit_image_for_channel(bytes, record.mime_type, options);
        if (!fitted.ok) {
            LOG_WARN("[channels] image attachment " + record.name + " sent as a file: " + fitted.error);
            return nullptr;
        }
        ImageCardFields fields;
        fields.kind = "attachment";
        fields.data_base64 = base64_encode(fitted.bytes);
        fields.mime_type = fitted.mime_type;
        fields.width = fitted.width;
        fields.height = fitted.height;
        fields.bytes = fitted.bytes.size();
        fields.name = record.name;
        std::string fallback = record.name;
        if (payload.is_object() && payload.value("source", std::string{}) == "tool") {
            fields.tool = payload.value("tool", std::string{});
            const bool generated = fields.tool == "image_generate";
            fields.kind = generated ? "generated" : "viewed";
            fields.title = generated ? "已生成图像" : "已查看图像";
            fields.tool_call_id = payload.value("tool_call_id", std::string{});
            fallback = fields.title + ":" + record.name;
        }
        return image_card(fields, fallback);
    }

    // 流式片段的 seq 在真正发出时编号:hub 会把排队中的片段合并,入队时编号会留下空洞。
    std::string stream_id_;
    std::uint64_t stream_seq_ = 0;
};

std::string permission_choice_label(const std::string& choice) {
    if (choice.rfind("allow", 0) == 0) return "已允许";
    if (choice == "deny") return "已拒绝";
    return "已处理";
}

std::string question_close_label(const std::string& reason) {
    if (reason == "answered") return "已回答";
    if (reason == "timeout") return "已超时";
    if (reason == "cancelled") return "已取消";
    if (reason == "interjected") return "已改为直接输入";
    return "已结束";
}

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

std::string with_session_tag(const im::Capabilities& caps, const std::string& text, const std::string& session_id) {
    if (!caps.session_id_tag || text.empty() || session_id.empty()) return text;
    return text + "\n\n<session_id>" + session_id + "</session_id>";
}

std::shared_ptr<im::Transport> TransportSlot::get() const {
    std::lock_guard<std::mutex> lock(mu_);
    return transport_;
}

void TransportSlot::set(std::shared_ptr<im::Transport> transport) {
    std::lock_guard<std::mutex> lock(mu_);
    transport_ = std::move(transport);
}

Projection::Projection(BindingRecord record, ProjectionDeps deps)
    : record_(std::move(record)), deps_(std::move(deps)) {}

Projection::~Projection() { stop(); }

void Projection::start() {
    {
        std::lock_guard<std::recursive_mutex> lock(mu_);
        if (started_) return;
        started_ = true;
    }
    hub_.enable(record_.session_id, std::make_shared<ImSender>(record_.address, record_.session_id, record_.cwd,
                                                               deps_.transport, deps_.images));
    std::weak_ptr<Projection> weak = shared_from_this();
    // 先订阅再读快照,避免两者之间产生的请求被漏掉。
    subscription_ = deps_.sessions->subscribe(record_.session_id, [weak](const SessionEvent& event) {
        if (auto self = weak.lock()) self->on_event(event);
    });
    if (auto pending = deps_.sessions->snapshot_pending_questions(record_.session_id)) {
        std::lock_guard<std::recursive_mutex> lock(mu_);
        emit_question_action(questions_.merge_snapshot(std::move(*pending)));
    }
    if (deps_.pending_permissions) {
        const auto pending = deps_.pending_permissions(record_.session_id);
        std::lock_guard<std::recursive_mutex> lock(mu_);
        for (const auto& request : pending) permission_locked(request);
    }
}

void Projection::stop(StopMode mode) {
    SessionClient::SubscriptionId subscription = 0;
    bool background = false;
    {
        std::lock_guard<std::recursive_mutex> lock(mu_);
        if (!started_ || closed_) return;
        if (mode == StopMode::Drain) {
            settle_held_locked();
            flush_locked();
        } else {
            held_.reset();
            batch_.clear();
        }
        discard_stream_locked("ended");
        closed_ = true;
        background = background_;
        subscription = subscription_;
        subscription_ = 0;
    }
    if (subscription) deps_.sessions->unsubscribe(record_.session_id, subscription);
    // 后台投影所在的 IM 会话已归别的会话使用,「正在输入」由那边管。
    if (!background) set_typing(false);
    if (mode == StopMode::Drain) hub_.drain_outbound();
    hub_.disable();
}

void Projection::move_to_background(std::string title) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (!started_ || closed_ || background_) return;
    settle_held_locked();
    flush_locked();
    discard_stream_locked("ended");
    background_ = true;
    background_title_ = std::move(title);
    // 这个 IM 会话已经换到别的会话:旧会话的「正在输入」不能再挂着。
    set_typing(false);
}

std::optional<std::chrono::steady_clock::time_point> Projection::background_finished_at() const {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    return background_finished_at_;
}

void Projection::background_event_locked(const SessionEvent& event) {
    if (background_finished_at_) return;
    const auto& p = event.payload;
    switch (event.kind) {
        case SessionEventKind::BusyChanged:
            if (p.value("busy", false)) return;
            [[fallthrough]];
        case SessionEventKind::Done:
            background_finished_at_ = std::chrono::steady_clock::now();
            enqueue_text_locked(texts::background_finished(background_title_, record_.session_id,
                                                           p.value("outcome", std::string{})),
                                reply_context_);
            return;
        case SessionEventKind::PermissionRequest:
        case SessionEventKind::QuestionRequest:
            if (background_waiting_noted_) return;
            background_waiting_noted_ = true;
            enqueue_text_locked(texts::background_waiting(background_title_, record_.session_id), reply_context_);
            return;
        default:
            return;
    }
}

void Projection::set_typing(bool on) {
    const auto transport = deps_.transport->get();
    if (transport && transport->capabilities().supports_typing) transport->set_typing(record_.address, on);
}

namespace {

std::string reply_context_text(const nlohmann::json& reply_context) {
    return reply_context.is_object() && !reply_context.empty() ? reply_context.dump() : std::string{};
}

} // namespace

im::Capabilities Projection::capabilities() const {
    const auto transport = deps_.transport->get();
    return transport ? transport->capabilities() : im::Capabilities{};
}

void Projection::enqueue_text_locked(const std::string& text, const nlohmann::json& reply_context, TextKind kind,
                                     bool error) {
    if (closed_ || text.empty()) return;
    rc::OutboundMessage message;
    // 助手正文走 send_text;其余文字是提示,插件声明了 notice 卡片时以卡片发出。
    message.type = kind == TextKind::Assistant ? "assistant_message" : "notice";
    message.text = text;
    if (error) message.payload = {{"error", true}};
    message.in_reply_to = reply_context_text(reply_context);
    hub_.notify_outbound(std::move(message));
}

void Projection::enqueue_card_locked(const nlohmann::json& card, const nlohmann::json& reply_context,
                                     const std::string& tag) {
    if (closed_ || !card.is_object()) return;
    if (!tag.empty()) cards_.add(card, tag);
    rc::OutboundMessage message;
    message.type = "card";
    message.text = card.value("fallback_text", std::string{});
    message.payload = card;
    message.in_reply_to = reply_context_text(reply_context);
    hub_.notify_outbound(std::move(message));
}

void Projection::update_cards_locked(const std::vector<CardBook::Entry>& entries, const std::string& state,
                                     const std::string& text, const std::string& fallback) {
    bool fallback_sent = false;
    for (const auto& entry : entries) {
        if (closed_) return;
        rc::OutboundMessage message;
        message.type = "card_update";
        // 一组卡片只配一段兜底文字,避免没有卡片能力的平台收到重复提示。
        if (!fallback_sent) message.text = fallback;
        fallback_sent = true;
        message.payload = card_update(entry.card, state, text);
        hub_.notify_outbound(std::move(message));
    }
}

void Projection::flush_locked() {
    if (batch_.empty()) return;
    auto text = std::move(batch_);
    batch_.clear();
    enqueue_text_locked(text, reply_context_, TextKind::Assistant);
}

void Projection::say(const std::string& text, const nlohmann::json& reply_context) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    flush_locked();
    enqueue_text_locked(text, reply_context);
}

void Projection::say_card(const nlohmann::json& card, const nlohmann::json& reply_context) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    flush_locked();
    enqueue_card_locked(card, reply_context, {});
}

void Projection::update_card(const nlohmann::json& card, const std::string& state, const std::string& text) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    CardBook::Entry entry;
    entry.card = {{"id", card.value("id", std::string{})}, {"type", card.value("type", std::string{})}};
    update_cards_locked({entry}, state, text);
}

Projection::CardCheck Projection::check_card(const std::string& card_id) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    const auto entry = cards_.find(card_id);
    if (!entry) return CardCheck::Unknown;
    if (!entry->open || closed_ || background_) return CardCheck::Stale;
    // 提问卡片 tag 形如 q:<请求 id>:<第几题>:只有正在问的那一题有效(/aq 不带编号,答的是队首)。
    if (entry->tag.rfind("q:", 0) == 0) {
        const auto split = entry->tag.rfind(':');
        const auto request_id = entry->tag.substr(2, split - 2);
        const auto index = static_cast<std::size_t>(std::stoul(entry->tag.substr(split + 1)));
        return questions_.is_current_question(request_id, index) ? CardCheck::Valid : CardCheck::Stale;
    }
    if (entry->tag.rfind("perm:", 0) == 0)
        return permissions_.count(entry->tag.substr(5)) ? CardCheck::Valid : CardCheck::Stale;
    return CardCheck::Valid;
}

std::vector<std::string> Projection::capture_system_messages(const std::function<void()>& run) {
    {
        std::lock_guard<std::recursive_mutex> lock(mu_);
        capture_thread_ = std::this_thread::get_id();
        captured_.clear();
    }
    // 不持锁执行:命令可能等待会话工作线程,而那个线程投递事件时要拿本对象的锁。
    try {
        run();
    } catch (...) {
        std::lock_guard<std::recursive_mutex> lock(mu_);
        capture_thread_ = {};
        captured_.clear();
        throw;
    }
    std::lock_guard<std::recursive_mutex> lock(mu_);
    capture_thread_ = {};
    auto captured = std::move(captured_);
    captured_.clear();
    return captured;
}

void Projection::relay_next_notice(std::map<std::string, std::string> codes,
                                   std::chrono::steady_clock::time_point deadline) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    relay_codes_ = std::move(codes);
    relay_deadline_ = deadline;
}

void Projection::system_message_locked(const nlohmann::json& payload) {
    const auto content = payload.value("content", std::string{});
    if (capture_thread_ == std::this_thread::get_id()) {
        if (!content.empty()) captured_.push_back(content);
        return;
    }
    if (relay_codes_.empty()) return;
    if (std::chrono::steady_clock::now() > relay_deadline_) {
        relay_codes_.clear();
        return;
    }
    std::string code;
    const auto meta = payload.value("metadata", nlohmann::json::object());
    if (meta.is_object() && meta.contains("system_notice") && meta["system_notice"].is_object())
        code = meta["system_notice"].value("code", std::string{});
    const auto it = relay_codes_.find(code);
    if (it == relay_codes_.end()) return;
    // 映射值里的 {} 换成通知原文(截到 300 字),为空时直接用原文。
    auto text = it->second.empty() ? std::string("{}") : it->second;
    const auto slot = text.find("{}");
    if (slot != std::string::npos) text.replace(slot, 2, one_line(content, 300));
    relay_codes_.clear();
    flush_locked();
    enqueue_text_locked(text, reply_context_);
}

void Projection::emit_question_action(const rc::ChannelQuestionAction& action) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (action.outbound_texts.empty()) return;
    flush_locked();
    for (std::size_t i = 0; i < action.outbound_texts.size(); ++i) {
        const auto& text = action.outbound_texts[i];
        if (!action.prompt_index || *action.prompt_index != i || !action.prompt.is_object()) {
            enqueue_text_locked(text, reply_context_);
            continue;
        }
        // 新的一题(或重发同一题):同一批之前的题目卡片失效。
        const auto request_id = action.prompt.value("request_id", std::string{});
        update_cards_locked(cards_.close_tag_prefix("q:" + request_id + ":"), "expired", {});
        enqueue_card_locked(question_card(action.prompt, text, wall_ms()), reply_context_,
                            "q:" + request_id + ":" +
                                std::to_string(action.prompt.value("index", static_cast<std::size_t>(1))));
    }
}

void Projection::permission_locked(const nlohmann::json& request) {
    const auto id = request.value("request_id", std::string{});
    if (id.empty() || closed_permissions_.count(id) || permissions_.count(id)) return;
    permissions_[id] = request;
    flush_locked();
    const auto args = rc::chunk_rc_session_output(request.value("args", nlohmann::json::object()).dump(), 1500);
    const auto tool = request.value("tool", std::string{});
    const auto preview = args.empty() ? std::string{} : args.front();
    enqueue_card_locked(permission_card(id, tool, preview, texts::permission_prompt(id, tool, preview)),
                        reply_context_, "perm:" + id);
}

bool Projection::take_permission(const std::string& request_id) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    return permissions_.erase(request_id) > 0;
}

std::vector<std::string> Projection::pending_permission_ids() const {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    std::vector<std::string> ids;
    for (const auto& [id, request] : permissions_) ids.push_back(id);
    return ids;
}

std::vector<std::string> Projection::pending_question_texts() {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    return questions_.announce_current().outbound_texts;
}

void Projection::on_event(const SessionEvent& event) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (closed_ || !event.payload.is_object()) return;
    if (background_) {
        background_event_locked(event);
        return;
    }
    try {
        const auto& p = event.payload;
        switch (event.kind) {
            case SessionEventKind::Message: {
                const auto role = p.value("role", std::string{});
                if (role == "user") {
                    // 写完的答复先发出去;插话时这一轮还没结束,过程继续留着。
                    if (held_ && !held_->used_tools) release_held_locked();
                    flush_locked();
                    // 用户已经往下说了:上一回合的「下一步」按钮失效。
                    update_cards_locked(cards_.close_tag("next"), "expired", {});
                    reply_context_ = nlohmann::json::object();
                    const auto meta = p.value("metadata", nlohmann::json::object());
                    if (meta.is_object() && meta.contains("channel") && meta["channel"].is_object())
                        reply_context_ = meta["channel"].value("reply_context", nlohmann::json::object());
                    sent_attachments_.clear();
                    return;
                }
                if (role == "system") {
                    const auto meta = p.value("metadata", nlohmann::json::object());
                    if (meta.is_object() && meta.contains("system_notice") && meta["system_notice"].is_object() &&
                        meta["system_notice"].value("code", std::string{}) == "response_corrupted_retry")
                        discard_stream_locked("corrupted");
                    system_message_locked(p);
                    return;
                }
                break;
            }
            case SessionEventKind::BusyChanged:
                if (p.value("busy", false)) {
                    set_typing(true);
                } else {
                    release_held_locked();  // 没等到答复就结束了:发最后一条
                    flush_locked();
                    discard_stream_locked("ended");
                    set_typing(false);
                }
                return;
            case SessionEventKind::Done:
                release_held_locked();
                flush_locked();
                discard_stream_locked("ended");
                set_typing(false);
                return;
            case SessionEventKind::ModelStepStart:
            case SessionEventKind::ModelStepFinish:
                track_step_locked(event);
                return;
            case SessionEventKind::Token:
                stream_token_locked(p.value("text", std::string{}));
                return;
            case SessionEventKind::TranscriptReplace:
                discard_stream_locked("replaced");
                return;
            case SessionEventKind::QuestionRequest: {
                release_current_step_locked();
                auto request = rc::ChannelQuestionBridge::request_from_event(
                    p, event.seq, rc::ChannelQuestionBridge::Clock::now());
                if (request) emit_question_action(questions_.add_request(std::move(*request)));
                return;
            }
            case SessionEventKind::QuestionClosed: {
                const auto request_id = p.value("request_id", std::string{});
                const auto reason = p.value("reason", std::string("closed"));
                update_cards_locked(cards_.close_tag_prefix("q:" + request_id + ":"), "closed",
                                    question_close_label(reason));
                emit_question_action(questions_.close_request(request_id, reason));
                return;
            }
            case SessionEventKind::PermissionRequest:
                release_current_step_locked();
                permission_locked(p);
                return;
            case SessionEventKind::PermissionClosed: {
                const auto id = p.value("request_id", std::string{});
                // 在 IM 里 /approve 时请求已被 take_permission 取走(那边另有回复),卡片仍要关掉;
                // 「已处理」的文字只给在别处处理的请求。
                const bool pending = permissions_.erase(id) > 0;
                const auto closed = cards_.close_tag("perm:" + id);
                if (pending || !closed.empty()) {
                    flush_locked();
                    const auto choice = p.value("choice", std::string("closed"));
                    const auto fallback = pending ? texts::permission_closed(id, choice) : std::string{};
                    if (!closed.empty()) update_cards_locked(closed, "closed", permission_choice_label(choice), fallback);
                    else enqueue_text_locked(fallback, reply_context_);
                }
                closed_permissions_.insert(id);
                closed_order_.push_back(id);
                if (closed_order_.size() > kMaxClosedPermissions) {
                    closed_permissions_.erase(closed_order_.front());
                    closed_order_.erase(closed_order_.begin());
                }
                return;
            }
            default:
                break;
        }
        if (assistant_event_locked(event)) return;
        nlohmann::json files = nlohmann::json::array();
        if (event.kind == SessionEventKind::Message && p.value("role", std::string{}) == "assistant")
            files = output_attachments_from_content_parts(p.value("content_parts", nlohmann::json::array()));
        nlohmann::json source;
        if (event.kind == SessionEventKind::ToolEnd) {
            files = p.value("attachments", nlohmann::json::array());
            // 工具结果里的图是 AI 看过的(网页上的「已查看 N 张图像」):带上是哪个工具。
            source = {{"source", "tool"},
                      {"tool", p.value("tool", std::string{})},
                      {"tool_call_id", p.value("tool_call_id", std::string{})}};
        }
        if (files.is_array() && !files.empty()) {
            // 回复自带的图片跟着这条回复走;工具产出的文件不带出过程说明。
            if (event.kind == SessionEventKind::Message) release_current_step_locked();
            flush_locked();
            for (const auto& file : files) {
                if (!file.is_object()) continue;
                const auto id = file.value("id", std::string{});
                if (id.empty() || !sent_attachments_.insert(id).second) continue;
                rc::OutboundMessage message;
                message.type = "file";
                message.attachment = file;
                message.payload = source;
                message.in_reply_to = reply_context_.empty() ? std::string{} : reply_context_.dump();
                hub_.notify_outbound(std::move(message));
            }
        }
    } catch (const std::exception& e) {
        LOG_WARN(std::string("[channels] cannot project session event: ") + e.what());
    }
}

} // namespace acecode::channels::core
