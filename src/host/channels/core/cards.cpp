#include "cards.hpp"

#include "llm/inline_visual_blocks.hpp"
#include "platform/crypto/secure_random.hpp"
#include "tool/task_complete_tool.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string_view>

namespace acecode::channels::core {
namespace {

bool is_continuation(unsigned char byte) { return (byte & 0xC0) == 0x80; }

// 末尾残缺的 UTF-8 多字节序列(还没收全的字)。
std::size_t incomplete_utf8_tail(std::string_view text) {
    for (std::size_t back = 1; back <= 4 && back <= text.size(); ++back) {
        const auto byte = static_cast<unsigned char>(text[text.size() - back]);
        if (is_continuation(byte)) continue;
        const std::size_t need = byte >= 0xF0 ? 4 : byte >= 0xE0 ? 3 : byte >= 0xC0 ? 2 : 1;
        return need > back ? back : 0;
    }
    return 0;
}

// 末行(还没换行的那部分)是否可能是代码块围栏的开头:行首最多 3 个空格之后是 ` 或 ~,
// 或者只有空格(下一片可能接着写围栏)。
bool tail_may_open_fence(std::string_view line) {
    std::size_t spaces = 0;
    while (spaces < line.size() && spaces < 3 && line[spaces] == ' ') ++spaces;
    if (spaces == line.size()) return !line.empty();
    return line[spaces] == '`' || line[spaces] == '~';
}

// 把文本放进代码块,围栏比正文里最长的反引号串多一个。
std::string fenced(const std::string& text) {
    std::size_t longest = 0, run = 0;
    for (const char c : text) {
        run = c == '`' ? run + 1 : 0;
        if (run > longest) longest = run;
    }
    const std::string fence(std::max<std::size_t>(3, longest + 1), '`');
    return fence + "\n" + text + "\n" + fence;
}

std::int64_t steady_ticks() {
    return std::chrono::steady_clock::now().time_since_epoch().count();
}

} // namespace

std::string new_card_id() {
    auto token = platform::secure_random_token(12);
    if (token.empty()) {
        // 随机源不可用时退回计数加时钟:id 只用来判断卡片是否失效,不是凭据。
        static std::atomic<std::uint64_t> counter{0};
        token = std::to_string(steady_ticks()) + "-" + std::to_string(++counter);
    }
    return "c_" + token;
}

std::string new_stream_id() {
    auto token = platform::secure_random_token(12);
    if (token.empty()) token = std::to_string(steady_ticks());
    return "s_" + token;
}

nlohmann::json command_action(const std::string& id, const std::string& label, const std::string& command,
                              const std::string& style) {
    nlohmann::json action{{"id", id}, {"label", label}, {"command", command}};
    if (!style.empty()) action["style"] = style;
    return action;
}

nlohmann::json fill_action(const std::string& id, const std::string& label, const std::string& fill) {
    return {{"id", id}, {"label", label}, {"fill", fill}};
}

nlohmann::json make_card(const std::string& type, const std::string& fallback_text) {
    return {{"acecode", kCardMarker}, {"type", type}, {"id", new_card_id()}, {"fallback_text", fallback_text}};
}

nlohmann::json notice_card(const std::string& text, bool error) {
    auto card = make_card("notice", text);
    card["body"] = text;
    card["level"] = error ? "error" : "info";
    return card;
}

nlohmann::json permission_card(const std::string& request_id, const std::string& tool, const std::string& args,
                               const std::string& fallback_text) {
    auto card = make_card("permission", fallback_text);
    card["title"] = "需要你确认一个操作:" + tool;
    if (!args.empty()) card["body"] = fenced(args);
    card["request_id"] = request_id;
    card["tool"] = tool;
    card["actions"] = nlohmann::json::array({command_action("approve", "允许", "/approve " + request_id, "primary"),
                                             command_action("deny", "拒绝", "/deny " + request_id, "danger")});
    return card;
}

nlohmann::json question_card(const nlohmann::json& prompt, const std::string& fallback_text, std::int64_t now_ms) {
    auto card = make_card("question", fallback_text);
    const auto header = prompt.value("header", std::string{});
    const auto index = prompt.value("index", static_cast<std::size_t>(1));
    const bool multi = prompt.value("multi_select", false);
    card["title"] = header.empty() ? std::string("需要你回答") : header;
    card["body"] = prompt.value("text", std::string{});
    card["request_id"] = prompt.value("request_id", std::string{});
    card["index"] = index;
    card["total"] = prompt.value("total", static_cast<std::size_t>(1));
    card["header"] = header;
    card["multi_select"] = multi;
    card["allow_custom"] = true;
    card["answer"] = {{"prefix", "/aq "}, {"separator", ","}};
    nlohmann::json options = nlohmann::json::array();
    nlohmann::json actions = nlohmann::json::array();
    std::size_t number = 0;
    for (const auto& option : prompt.value("options", nlohmann::json::array())) {
        const auto value = std::to_string(++number);
        const auto label = option.value("label", std::string{});
        options.push_back({{"value", value}, {"label", label}, {"description", option.value("description", std::string{})}});
        if (!multi) actions.push_back(command_action("option-" + value, label, "/aq " + value, number == 1 ? "primary" : ""));
    }
    if (index > 1) actions.push_back(command_action("back", "上一题", "/aq --back"));
    actions.push_back(command_action("cancel", "取消提问", "/aq --cancel"));
    card["options"] = std::move(options);
    card["actions"] = std::move(actions);
    if (const auto remaining = prompt.value("remaining_s", static_cast<std::int64_t>(0)); remaining > 0)
        card["expires_at_ms"] = now_ms + remaining * 1000;
    return card;
}

nlohmann::json next_step_card(const std::string& arguments_json, const std::string& fallback_text) {
    const auto call = parse_task_complete_call(arguments_json);
    if (call.summary.empty() || !call.box_shown || call.ask.empty()) return nullptr;
    auto card = make_card("next_step", fallback_text);
    card["body"] = call.summary;
    card["ask"] = call.ask;
    nlohmann::json actions = nlohmann::json::array();
    for (std::size_t i = 0; i < call.actions.size(); ++i)
        actions.push_back(command_action("reply-" + std::to_string(i + 1), call.actions[i], call.actions[i],
                                         i == 0 ? "primary" : ""));
    card["actions"] = std::move(actions);
    return card;
}

nlohmann::json paged_card(const PagedOutput& output, std::size_t page, const CardList& list) {
    const auto count = output.pages.size();
    const auto fallback = render_page(output, page);
    const bool listing = !list.title.empty() && !list.items.empty() && output.page_first_row.size() == count &&
                         page >= 1 && page <= count;
    auto card = make_card(listing ? "list" : "notice", fallback);
    nlohmann::json actions = nlohmann::json::array();
    if (count > 1 && page >= 1 && page <= count) {
        card["page"] = {{"current", page}, {"total", count}};
        if (page > 1) actions.push_back(command_action("prev", "上一页", "/more " + std::to_string(page - 1)));
        if (page < count) actions.push_back(command_action("next", "下一页", "/more " + std::to_string(page + 1)));
    }
    if (listing) {
        card["title"] = list.title;
        const auto first = output.page_first_row[page - 1];
        const auto last = page < count ? output.page_first_row[page] : list.items.size();
        nlohmann::json items = nlohmann::json::array();
        for (std::size_t i = first; i < last && i < list.items.size(); ++i) {
            const auto& item = list.items[i];
            nlohmann::json entry{{"index", i + 1}, {"title", item.title}, {"actions", item.actions}};
            if (!item.subtitle.empty()) entry["subtitle"] = item.subtitle;
            if (item.current) entry["current"] = true;
            items.push_back(std::move(entry));
        }
        card["items"] = std::move(items);
    } else {
        card["body"] = page >= 1 && page <= count ? (output.heading.empty() ? std::string{} : output.heading + "\n") +
                                                        output.pages[page - 1]
                                                  : fallback;
        card["level"] = "info";
    }
    if (!actions.empty()) card["actions"] = std::move(actions);
    return card;
}

nlohmann::json choice_card(const std::string& title, const std::vector<ChoiceOption>& options,
                           const std::string& body, const std::string& fallback_text) {
    auto card = make_card("choice", fallback_text);
    card["title"] = title;
    if (!body.empty()) card["body"] = body;
    nlohmann::json items = nlohmann::json::array();
    for (const auto& option : options) {
        nlohmann::json item{{"label", option.label}, {"command", option.command}};
        if (!option.description.empty()) item["description"] = option.description;
        if (option.current) item["current"] = true;
        items.push_back(std::move(item));
    }
    card["options"] = std::move(items);
    return card;
}

nlohmann::json status_card(const std::string& title, const std::vector<std::pair<std::string, std::string>>& fields,
                           const std::string& body, const std::string& fallback_text) {
    auto card = make_card("status", fallback_text);
    card["title"] = title;
    if (!body.empty()) card["body"] = body;
    nlohmann::json items = nlohmann::json::array();
    for (const auto& [label, value] : fields) items.push_back({{"label", label}, {"value", value}});
    card["fields"] = std::move(items);
    return card;
}

nlohmann::json image_card(const ImageCardFields& fields, const std::string& fallback_text) {
    auto card = make_card("image", fallback_text);
    card["kind"] = fields.kind;
    card["data"] = fields.data_base64;
    card["mime_type"] = fields.mime_type;
    card["width"] = fields.width;
    card["height"] = fields.height;
    card["bytes"] = fields.bytes;
    if (fields.index > 0) card["index"] = fields.index;
    if (!fields.stream_id.empty()) card["stream_id"] = fields.stream_id;
    if (!fields.name.empty()) card["name"] = fields.name;
    if (!fields.title.empty()) card["title"] = fields.title;
    if (!fields.tool.empty()) card["tool"] = fields.tool;
    if (!fields.tool_call_id.empty()) card["tool_call_id"] = fields.tool_call_id;
    return card;
}

std::string figure_marker(int index) { return "[图 " + std::to_string(index) + "]"; }

nlohmann::json card_update(const nlohmann::json& card, const std::string& state, const std::string& text) {
    return {{"card_id", card.value("id", std::string{})},
            {"type", card.value("type", std::string{})},
            {"state", state},
            {"text", text}};
}

std::string stream_visible_text(const std::string& raw, bool figures_as_images) {
    std::string_view view(raw);
    const auto newline = view.rfind('\n');
    const auto line_start = newline == std::string_view::npos ? 0 : newline + 1;
    if (tail_may_open_fence(view.substr(line_start))) view = view.substr(0, line_start);
    if (figures_as_images) {
        std::string visible;
        std::size_t cursor = 0;
        int index = 0;
        for (const auto& figure : find_inline_figure_blocks(view)) {
            visible.append(view.substr(cursor, figure.begin - cursor));
            if (!figure.closed) {
                cursor = view.size();
                break;
            }
            visible += figure_marker(++index);
            cursor = figure.end;
        }
        if (cursor < view.size()) visible.append(view.substr(cursor));
        visible.resize(visible.size() - incomplete_utf8_tail(visible));
        return visible;
    }
    for (const auto& block : find_inline_visual_blocks(view)) {
        if (block.closed) continue;
        view = view.substr(0, block.begin);
        break;
    }
    auto visible = replace_inline_visual_blocks(view, kInlineVisualPlaceholder);
    visible.resize(visible.size() - incomplete_utf8_tail(visible));
    return visible;
}

std::size_t utf8_codepoints(const std::string& text) {
    std::size_t count = 0;
    for (const char c : text)
        if (!is_continuation(static_cast<unsigned char>(c))) ++count;
    return count;
}

void CardBook::add(const nlohmann::json& card, const std::string& tag) {
    Entry entry;
    entry.id = card.value("id", std::string{});
    entry.type = card.value("type", std::string{});
    entry.tag = tag;
    entry.card = {{"id", entry.id}, {"type", entry.type}};
    if (entry.id.empty()) return;
    entries_.push_back(std::move(entry));
    while (entries_.size() > capacity_) entries_.pop_front();
}

std::optional<CardBook::Entry> CardBook::find(const std::string& id) const {
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it)
        if (it->id == id) return *it;
    return std::nullopt;
}

std::vector<CardBook::Entry> CardBook::close_tag(const std::string& tag) {
    std::vector<Entry> closed;
    for (auto& entry : entries_) {
        if (!entry.open || entry.tag != tag) continue;
        entry.open = false;
        closed.push_back(entry);
    }
    return closed;
}

std::vector<CardBook::Entry> CardBook::close_tag_prefix(const std::string& prefix) {
    std::vector<Entry> closed;
    for (auto& entry : entries_) {
        if (!entry.open || entry.tag.compare(0, prefix.size(), prefix) != 0) continue;
        entry.open = false;
        closed.push_back(entry);
    }
    return closed;
}

std::optional<CardBook::Entry> CardBook::close(const std::string& id) {
    for (auto& entry : entries_) {
        if (entry.id != id || !entry.open) continue;
        entry.open = false;
        return entry;
    }
    return std::nullopt;
}

} // namespace acecode::channels::core
