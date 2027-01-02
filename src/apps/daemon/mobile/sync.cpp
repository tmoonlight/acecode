#include "present.hpp"
#include "agent/agent_loop.hpp"
#include "agent/event_payload/message_payload.hpp"
#include "image/image_processor.hpp"
#include "session/session_manager.hpp"
#include "session_host/local_session_client.hpp"
#include "skills/skill_usage_store.hpp"
#include "utils/time.hpp"
#include "utils/utf8_path.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace acecode::daemon {
using namespace ace::mobile;
using Kind = SessionEventKind;

namespace {
// Width and height stand near the beginning of the file. The same picture is
// asked for with every page of history, so what was read once is kept.
std::optional<std::pair<int,int>> picture_shape(const std::string& path, uintmax_t size) {
    static std::mutex guard;
    static std::map<std::string,std::optional<std::pair<int,int>>> known;
    const auto key = path + "\n" + std::to_string(size);
    std::lock_guard<std::mutex> lock(guard);
    if (const auto it = known.find(key); it != known.end()) return it->second;
    std::string head(static_cast<size_t>(std::min<uintmax_t>(size,256 * 1024)),'\0');
    std::ifstream stream(path_from_utf8(path),std::ios::binary);
    stream.read(head.data(),static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<size_t>(std::max<std::streamsize>(0,stream.gcount())));
    const auto info = image::probe_image_info(head);
    if (known.size() >= 4096) known.clear();
    return known[key] = info && info->width > 0 && info->height > 0
        ? std::optional(std::pair{info->width,info->height}) : std::nullopt;
}
} // namespace

void SessionBridge::Inbox::accept(const SessionEvent& event) {
    std::lock_guard<std::mutex> lock(mutex);
    if (overflow) return;
    bytes += event.payload.dump(-1,' ',false,Json::error_handler_t::replace).size();
    if (events.size() >= 1024 || bytes > 2 * maxMessageBytes) overflow = true;
    else events.push_back(event);
}

void SessionBridge::leave() {
    subscription_.reset();
    inbox_.reset();
    watched_.reset();
    epoch_.clear();
    session_.clear();
    workspace_.clear();
    before_.clear();
    stream_.clear();
    watch_.clear();
    history_.clear();
    message_scope_.clear();
    mode_.clear();
    files_.clear();
    media_.clear();
    project_roots_.clear();
    reading_.clear();
    began_ = 0;
    last_outputs_ = Json();
    outputs_due_ = false;
    controls_.clear();
    controls_due_ = {};
    goal_ = Json();
    goal_due_ = true;
    turn_ended_ = true;
    cursor_ = 0;
}

Json SessionBridge::page(size_t end) {
    auto first = end;
    size_t budget = maxMessageBytes * 3 / 4;
    while (first > 0 && end - first < 64) {
        const auto size = history_.at(first-1).dump().size();
        if (size > budget) break;
        budget -= size;
        --first;
    }
    if (first && first == end) throw std::runtime_error("oversize row");
    Json items = Json::array();
    for (auto i = first; i < end; ++i) items.push_back(history_.at(i));
    auto previous = before_;
    before_ = first ? std::to_string(first) : "";
    return {{"type","page"},{"cursor",previous},{"watch",watch_},{"before",before_},
            {"epoch",epoch_},{"items",std::move(items)}};
}

// Pictures leave with an id the phone can fetch, without their path. Which
// model answered is told only to phones that may choose one.
Json SessionBridge::pictured(Json row) {
    if (!local_) for (const auto* key : {"model","tokens","images"}) row.erase(key);
    if (!row.contains("images")) return row;
    auto images = Json::array();
    for (const auto& item : row.at("images")) {
        std::error_code ec;
        const auto path = text(item,"path");
        const auto size = std::filesystem::file_size(path_from_utf8(path),ec);
        if (!local_ || ec) continue;
        Json image = {{"id",offer(path)},{"name",text(item,"name")},{"path",text(item,"name")},{"size",size}};
        // The phone leaves room in the right shape before the picture arrives.
        if (const auto shape = picture_shape(path,size)) image.update({{"width",shape->first},{"height",shape->second}});
        images.push_back(std::move(image));
    }
    if (images.empty()) row.erase("images");
    else row["images"] = std::move(images);
    return row;
}

Json SessionBridge::scoped(Json row) {
    // Web assistant IDs are content-derived. A repeated answer in two
    // different user turns must remain two separately selectable rows.
    if (text(row,"kind") == "user") message_scope_ = text(row,"id");
    if (text(row,"kind") == "assistant" || text(row,"kind") == "tool")
        row["id"] = message_scope_ + "/" + text(row,"id");
    return pictured(std::move(row));
}

void SessionBridge::read_history(SessionEntry& entry) {
    history_.clear();
    message_scope_.clear();
    began_ = 0;
    if (!entry.sm) return;
    for (const auto& message : entry.sm->load_active_messages()) {
        if (web::is_hidden_goal_context_message(message)) continue;
        // Whatever starts a turn is stored in the user's role.
        if (message.role == "user" && !flag(message.metadata,"turn_steer")) began_ = parse_iso8601_to_epoch_ms(message.timestamp);
        auto row = presentation::message(web::chat_message_to_payload_json(message));
        if (!row.empty()) history_.push_back(scoped(std::move(row)));
    }
}

int64_t SessionBridge::elapsed(const SessionEntry& entry) const {
    return entry.loop->is_busy() && began_ > 0 ? std::max<int64_t>(0,utils::now_epoch_ms() - began_) / 1000 : 0;
}

Json SessionBridge::snapshot(SessionEntry& entry) {
    auto [sequence, visible] = entry.loop->events().live_reply_snapshot();
    cursor_ = sequence;
    stream_.clear();
    before_.clear();
    read_history(entry);
    // The message that started the turn may not be stored yet.
    if (!began_ && entry.loop->is_busy()) began_ = utils::now_epoch_ms();
    auto result = page(history_.size());
    if (!visible.empty() && entry.loop->is_busy()) {
        stream_ = "partial:" + std::to_string(sequence);
        result["items"].push_back({{"kind","assistant"},{"id",stream_},
                                   {"streaming",true},{"text",std::move(visible)}});
    }
    result.update({{"type","snapshot"},{"seq",cursor_},{"turn",entry.loop->active_turn_id()},
                   {"busy",entry.loop->is_busy()},{"elapsed",elapsed(entry)},{"pending",pending(entry)}});
    return result;
}

Json SessionBridge::watch(const Json& request) {
    leave();
    const auto session = text(request,"session"), workspace = text(request,"workspace");
    auto entry = open(workspace,session);
    if (!entry || text(request,"watch").empty())
        return Json::array({{{"type","error"},{"watch",text(request,"watch")},{"error","denied"}}});
    workspace_ = workspace;
    session_ = session;
    watched_ = entry;
    watch_ = text(request,"watch");
    epoch_ = entry->loop->events().instance_id();
    cursor_ = request.value("since",uint64_t(0));
    auto& dispatcher = entry->loop->events();
    const auto high = dispatcher.current_seq();
    const bool resume = text(request,"epoch") == epoch_ && cursor_ && cursor_ <= high && high-cursor_ <= 1024;
    inbox_ = std::make_shared<Inbox>();
    auto listener = [weak = std::weak_ptr<Inbox>(inbox_)](const SessionEvent& event) {
        if (auto inbox = weak.lock()) inbox->accept(event);
    };
    const auto id = resume ? client_.subscribe_replay(session_,listener,cursor_) :
                             client_.subscribe(session_,listener,0);
    if (!id || registry_.acquire(session_) != entry) {
        if (id) client_.unsubscribe_and_wait(session_,id);
        leave();
        throw std::runtime_error("session lost");
    }
    subscription_ = ScopedSubscription(client_,session_,id);
    mark_read(*entry);
    outputs_due_ = true;
    auto out = Json::array();
    if (resume) {
        read_history(*entry);
        stream_ = text(request,"partial");
        if (stream_.rfind("partial:",0) != 0 || stream_.size() > 48) stream_.clear();
        drain(*entry,out);
        if (cursor_ >= high && !out.empty() && text(out.back(),"type") == "snapshot") return out;
        if (cursor_ >= high) {
            // Recover pagination for a connection whose host-side cursor was released.
            if (!history_.empty()) {
                const auto cursor = text(request,"before");
                if (!cursor.empty() && cursor.size() <= 12 &&
                    cursor.find_first_not_of("0123456789") == std::string::npos &&
                    std::stoull(cursor) <= history_.size()) before_ = cursor;
            }
            out.push_back({{"type","synced"},{"watch",watch_},{"epoch",epoch_},{"seq",cursor_},
                          {"turn",entry->loop->active_turn_id()},{"busy",entry->loop->is_busy()},{"elapsed",elapsed(*entry)},
                          {"pending",pending(*entry)}});
            return out;
        }
        out.clear();
    }
    out.push_back(snapshot(*entry));
    return out;
}

void SessionBridge::drain(SessionEntry& entry, Json& out) {
    std::deque<SessionEvent> queued;
    bool overflow;
    {
        std::lock_guard<std::mutex> lock(inbox_->mutex);
        queued.swap(inbox_->events);
        overflow = std::exchange(inbox_->overflow,false);
        inbox_->bytes = 0;
    }
    auto reset = [&] {
        out.clear();
        out.push_back(snapshot(entry));
    };
    if (overflow) return reset();
    auto data = Json::array();
    size_t bytes = 0;
    for (const auto& event : queued) {
        if (event.seq <= cursor_) continue;
        if (event.seq != cursor_ + 1 || event.kind == Kind::TranscriptReplace ||
            event.kind == Kind::TranscriptRewound) return reset();
        const auto& payload = event.payload;
        Json frame = {{"type","event"},{"watch",watch_},{"seq",event.seq},{"epoch",epoch_},{"kind","noop"}};
        Json row;
        switch (event.kind) {
        case Kind::Message:
            // The live transcript also echoes each call and its result as
            // messages. Tools have their own events, one row per call.
            if (flag(payload,"is_tool")) break;
            row = scoped(presentation::message(payload));
            if (!row.empty() && text(row,"kind") == "assistant" && !stream_.empty()) {
                frame["replaces"] = stream_;
                stream_.clear();
            }
            break;
        case Kind::Token:
            if (stream_.empty()) stream_ = "partial:" + std::to_string(event.seq);
            row = {{"kind","assistant"},{"id",stream_},{"streaming",true},{"text",text(payload,"text")}};
            frame["kind"] = "delta";
            break;
        case Kind::Reasoning:
            // Indicate work before the first visible token, never forward the
            // provider's private reasoning or insert it into the transcript.
            frame["kind"] = "thinking";
            break;
        case Kind::AgentProgress: frame.update({{"kind","progress"},{"text",presentation::progress(payload)}}); break;
        case Kind::ToolStart: row = presentation::tool_started(payload); break;
        case Kind::ToolEnd: row = pictured(presentation::tool_finished(payload)); break;
        case Kind::BackgroundTask:
        case Kind::TodoUpdated: controls_due_ = {}; break;
        case Kind::TurnDiff: row = presentation::review(payload); break;
        case Kind::PermissionRequest:
            row = presentation::approval(payload,entry.loop->cwd());
            frame["kind"] = "request";
            break;
        case Kind::QuestionRequest:
            row = presentation::question(payload);
            frame["kind"] = "request";
            break;
        case Kind::PermissionClosed:
        case Kind::QuestionClosed:
            frame.update({{"kind","close"},{"request",text(payload,"request_id")},
                          {"result",text(payload,"choice",text(payload,"reason","closed"))}});
            break;
        case Kind::GoalUpdated:
        case Kind::GoalCleared:
            goal_due_ = true;
            controls_due_ = {};
            break;
        case Kind::Usage:
        case Kind::SessionUpdated:
            controls_due_ = {};
            break;
        case Kind::BusyChanged:
        case Kind::Done:
            controls_due_ = {};
            frame.update({{"kind","status"},{"busy",flag(payload,"busy")},
                          {"turn",text(payload,"turn_id",entry.loop->active_turn_id())}});
            if (!flag(payload,"busy")) stream_.clear();
            if (event.kind == Kind::BusyChanged && flag(payload,"busy")) began_ = event.timestamp_ms;
            if (event.kind == Kind::Done && began_ > 0 && !text(payload,"turn_id").empty())
                row = presentation::turn_ended(text(payload,"turn_id"),event.timestamp_ms - began_,event.timestamp_ms,
                                               text(payload,"outcome"),
                                               payload.value("turn_usage",Json::object()));
            if (!row.empty()) row = pictured(std::move(row));
            // The phone is showing this result. The desktop need not flag it.
            if (event.kind == Kind::Done) {
                mark_read(entry);
                outputs_due_ = true;
                turn_ended_ = true;
            }
            break;
        default: break;
        }
        if (!row.empty()) {
            if (text(frame,"kind") == "noop") frame["kind"] = "item";
            frame["item"] = std::move(row);
        }
        cursor_ = event.seq;
        bytes += frame.dump().size();
        if (bytes > maxMessageBytes - 2048) return reset();
        data.push_back(std::move(frame));
    }
    if (!data.empty()) out.push_back({{"type","batch"},{"frames",std::move(data)}});
}

Json SessionBridge::poll() {
    auto result = Json::array();
    answered(result);
    if (!watch_.empty()) {
        auto entry = watched_.lock();
        const auto target = groups_.find(workspace_);
        if (!entry || registry_.acquire(session_) != entry || target == groups_.end() ||
            !accessible(*entry,target->second)) {
            result.push_back({{"type","error"},{"watch",watch_},{"error","denied"}});
            leave();
        } else {
            drain(*entry,result);
            // The desktop may change it too. This frame has no sequence number.
            const std::string mode = PermissionManager::mode_name(entry->perm->mode());
            if (local_ && mode != mode_) {
                mode_ = mode;
                result.push_back({{"type","mode"},{"watch",watch_},{"mode",mode}});
            }
            if (local_ && controls_due_ <= Clock::now()) {
                // Events ask for it at once. The rest, such as a model renamed
                // in the settings, is noticed within a second.
                controls_due_ = Clock::now() + std::chrono::seconds(1);
                auto frame = controls(*entry);
                if (auto shown = frame.dump(); shown != controls_) {
                    controls_ = std::move(shown);
                    result.push_back(std::move(frame));
                }
            }
            if (local_ && std::exchange(outputs_due_,false)) {
                auto list = outputs(*entry);
                if (list != last_outputs_) {
                    last_outputs_ = list;
                    result.push_back(std::move(list));
                }
            }
        }
    }
    if (refresh_ <= Clock::now()) {
        auto list = catalog();
        if (list != last_catalog_) {
            last_catalog_ = list;
            result.push_back(std::move(list));
        }
    }
    return result;
}
} // namespace acecode::daemon
