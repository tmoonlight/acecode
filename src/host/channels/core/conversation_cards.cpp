// Conversations 的卡片部分(docs/channel-platform-plugin.md「Rich messages」):命令回复画成卡片、
// 这个聊天里发出过的卡片(按钮按下时据此判断是否已失效)、没有投影时直接发出的提示。
// 卡片的兜底文字与以前的回复逐字相同,没有卡片能力的平台照旧收到文字。

#include "conversations.hpp"

#include "channels/core/platforms.hpp"
#include "config/vocab/permission_mode.hpp"
#include "utils/logger.hpp"

namespace acecode::channels::core {
namespace {

// 「思考深度:xxx」这类一行拆成标签与值(冒号是 ASCII)。
std::pair<std::string, std::string> split_label(const std::string& line) {
    const auto colon = line.find(':');
    if (colon == std::string::npos) return {line, {}};
    return {line.substr(0, colon), line.substr(colon + 1)};
}

} // namespace

void Conversations::reply_card(const im::Inbound& inbound, const nlohmann::json& card, const std::string& tag) {
    const auto key = inbound.address.key();
    {
        std::lock_guard<std::mutex> lock(mu_);
        card_books_[key].add(card, tag);
    }
    if (auto projection = projection_for(key)) {
        projection->say_card(card, inbound.reply_context);
        return;
    }
    const auto transport = transport_->get();
    if (!transport) return;
    const auto type = card.value("type", std::string{});
    const auto result = transport->capabilities().supports_card(type)
                            ? transport->send_card(inbound.address, card, inbound.reply_context)
                            : transport->send_text(inbound.address, card.value("fallback_text", std::string{}),
                                                   inbound.reply_context);
    if (!result.ok()) LOG_WARN("[channels/" + platform_ + "] reply failed: " + result.error);
}

void Conversations::expire_cards(const im::Inbound& inbound, const std::string& tag) {
    const auto key = inbound.address.key();
    std::vector<CardBook::Entry> closed;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (const auto it = card_books_.find(key); it != card_books_.end()) closed = it->second.close_tag(tag);
    }
    if (closed.empty()) return;
    const auto projection = projection_for(key);
    const auto transport = transport_->get();
    for (const auto& entry : closed) {
        if (projection) {
            projection->update_card(entry.card, "expired", {});
        } else if (transport && transport->capabilities().supports_card(entry.type)) {
            transport->update_card(inbound.address, card_update(entry.card, "expired", {}));
        }
    }
}

bool Conversations::reject_stale_card_action(const im::Inbound& inbound) {
    if (!inbound.card_action.is_object()) return false;
    const auto id = inbound.card_action.value("card_id", std::string{});
    const auto key = inbound.address.key();
    if (const auto projection = projection_for(key)) {
        const auto check = projection->check_card(id);
        if (check == Projection::CardCheck::Valid) return false;
        if (check == Projection::CardCheck::Unknown) {
            std::lock_guard<std::mutex> lock(mu_);
            const auto it = card_books_.find(key);
            const auto entry = it == card_books_.end() ? std::nullopt : it->second.find(id);
            if (entry && entry->open) return false;
        }
    } else {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = card_books_.find(key);
        const auto entry = it == card_books_.end() ? std::nullopt : it->second.find(id);
        if (entry && entry->open) return false;
    }
    LOG_INFO("[channels/" + platform_ + "] stale card action in " + label_for(inbound.address) + " chat " +
             inbound.address.chat);
    reply(inbound, kStaleCardNotice);
    return true;
}

void Conversations::send_notice_direct(const im::Address& address, const std::string& text,
                                       const nlohmann::json& reply_context) {
    const auto transport = transport_->get();
    if (!transport) return;
    const auto result = transport->capabilities().supports_card("notice")
                            ? transport->send_card(address, notice_card(text), reply_context)
                            : transport->send_text(address, text, reply_context);
    if (!result.ok()) LOG_WARN("[channels/" + platform_ + "] reply failed: " + result.error);
}

void Conversations::show_help(const im::Inbound& inbound, bool owner) {
    const auto record = store_.binding(inbound.address.key());
    const auto plugin_commands = deps_.plugin_commands
                                     ? deps_.plugin_commands(record ? record->session_id : std::string{})
                                     : std::vector<PluginCommandEntry>{};
    auto card = make_card("menu", texts::help(owner, plugin_commands));
    card["title"] = "可用命令";
    nlohmann::json groups = nlohmann::json::array();
    auto entries = command_menu();
    for (std::size_t i = 0; i < plugin_commands.size() && i < kMaxHelpPluginCommands; ++i)
        entries.push_back(plugin_menu_entry(plugin_commands[i]));
    for (const auto& entry : entries) {
        if (groups.empty() || groups.back().value("title", std::string{}) != entry.group)
            groups.push_back({{"title", entry.group}, {"items", nlohmann::json::array()}});
        nlohmann::json item{{"name", entry.name},
                            {"short", entry.short_name},
                            {"args", entry.args},
                            {"description", entry.description}};
        if (entry.needs_argument) item["fill"] = entry.name + " ";
        else item["command"] = entry.name;
        groups.back()["items"].push_back(std::move(item));
    }
    card["groups"] = std::move(groups);
    auto note = plugin_commands_overflow(plugin_commands.size());
    if (!owner) note += (note.empty() ? "" : "\n") + texts::help_owner_note();
    if (!note.empty()) card["note"] = note;
    reply_card(inbound, card, "menu");
}

void Conversations::show_status(const im::Inbound& inbound, const BindingRecord& record,
                                const std::shared_ptr<Projection>& projection) {
    const auto& id = record.session_id;
    const auto info = session_info(id);
    std::vector<std::pair<std::string, std::string>> fields{
        {"平台", platform_label(platform_)},
        {"会话", info && !info->title.empty() ? info->title : id},
        {"位置", binding_location_label(record)},
        {"模型", info && !info->model_name.empty() ? info->model_name : std::string("默认")},
        {"状态", info && info->busy ? "执行中" : "空闲"},
        {"权限模式", info ? permission_mode_label(info->permission_mode) : std::string("不可用")},
        split_label(effort_status_text(deps_.model_state ? deps_.model_state(id) : std::nullopt, false))};
    for (const auto& request : projection->pending_permission_ids()) fields.emplace_back("待确认权限", request);
    std::string text, body;
    for (const auto& [label, value] : fields) text += (text.empty() ? "" : "\n") + label + ":" + value;
    for (const auto& line : projection->pending_question_texts()) {
        text += "\n" + line;
        body += (body.empty() ? "" : "\n") + line;
    }
    reply_card(inbound, status_card("当前会话", fields, body, text), "status");
}

void Conversations::show_models(const im::Inbound& inbound, const std::string& session_id) {
    const auto names = deps_.model_names ? deps_.model_names() : std::vector<std::string>{};
    const auto info = session_info(session_id);
    std::string text = "可用模型(* 为当前):";
    std::vector<ChoiceOption> options;
    for (const auto& name : names) {
        const bool current = info && info->model_name == name;
        text += "\n" + std::string(current ? "* " : "  ") + name;
        options.push_back({name, {}, current, "/m " + name});
    }
    reply_card(inbound, choice_card("可用模型", options, {}, text), "choice");
}

void Conversations::show_mode(const im::Inbound& inbound, const std::string& session_id) {
    const auto info = session_info(session_id);
    const auto current = info ? canonical_permission_mode_name(info->permission_mode) : std::string{};
    auto text = "权限模式:" + (info ? permission_mode_label(current) : std::string("不可用"));
    std::vector<ChoiceOption> options;
    for (const auto mode : {PermissionMode::Default, PermissionMode::Auto, PermissionMode::Yolo}) {
        const auto name = permission_mode_name(mode);
        const auto label = permission_mode_label(name);
        const auto command = std::string("/pm ") + name;
        options.push_back({label, {}, current == name, command});
        text += "\n" + command + "  " + label;
    }
    reply_card(inbound, choice_card("权限模式", options, {}, text), "choice");
}

void Conversations::show_effort(const im::Inbound& inbound, const std::string& session_id) {
    const auto state = deps_.model_state ? deps_.model_state(session_id) : std::nullopt;
    const auto text = effort_status_text(state, true);
    const auto efforts = available_efforts(state);
    if (efforts.empty()) {
        reply(inbound, text);
        return;
    }
    std::vector<ChoiceOption> options;
    for (const auto& effort : efforts)
        options.push_back({effort, {}, state->reasoning_effort && *state->reasoning_effort == effort, "/e " + effort});
    options.push_back({"模型预设", {}, !state->reasoning_effort, "/e default"});
    reply_card(inbound, choice_card("思考深度", options, {}, text), "choice");
}

void Conversations::verbose(const im::Inbound& inbound, bool owner, const std::string& argument) {
    if (!owner) {
        reply(inbound, "只有机主可以使用 /verbose。");
        return;
    }
    if (!deps_.verbose.reload || !deps_.verbose.set) {
        reply(inbound, "当前 ACECode 不支持 /verbose。");
        return;
    }
    if (!argument.empty()) {
        const bool on = argument == "on";
        std::string error;
        if (!deps_.verbose.set(on, &error)) {
            LOG_WARN("[channels/" + platform_ + "] cannot save /verbose: " + error);
            reply(inbound, texts::turn_failed("保存设置失败"));
            return;
        }
        reply(inbound, std::string(on ? "已改为每一步的回复都发" : "已改为只发最后一条回复") +
                           ",对所有消息通道生效。");
        return;
    }
    const bool current = deps_.verbose.reload();
    std::string text = std::string("回复发送方式:") + (current ? "每一步都发" : "只发最后一条");
    text += "\n/v on  每一步都发\n/v off  只发最后一条";
    reply_card(inbound,
               choice_card("回复发送方式", {{"每一步都发", {}, current, "/v on"}, {"只发最后一条", {}, !current, "/v off"}},
                           {}, text),
               "choice");
}

} // namespace acecode::channels::core
