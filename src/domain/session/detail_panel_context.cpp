#include "detail_panel_context.hpp"

#include "llm/message_predicates.hpp"
#include "utils/encoding.hpp"
#include "utils/http_url_validation.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string_view>

namespace acecode::detail_panel {

namespace {

using nlohmann::json;

constexpr std::size_t kMaxTabs = 24;
constexpr std::size_t kMaxPathBytes = 4096;
constexpr std::size_t kMaxTitleBytes = 200;
constexpr std::size_t kMaxUrlBytes = 2048;
constexpr std::size_t kMaxIdBytes = 128;

// 去掉换行与控制字符(含 U+0085 / U+2028 / U+2029),连续空白并成一个空格。
// 标题、网址、路径都要过这一步:它们最终出现在给模型的文字里,不能另起一行冒充结构。
std::string single_line(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    bool pending_space = false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto ch = static_cast<unsigned char>(value[i]);
        bool separator = ch < 0x20 || ch == 0x7f;
        std::size_t skip = 0;
        if (ch == 0xC2 && i + 1 < value.size() &&
            static_cast<unsigned char>(value[i + 1]) == 0x85) {
            separator = true;
            skip = 1;
        } else if (ch == 0xE2 && i + 2 < value.size() &&
                   static_cast<unsigned char>(value[i + 1]) == 0x80 &&
                   (static_cast<unsigned char>(value[i + 2]) == 0xA8 ||
                    static_cast<unsigned char>(value[i + 2]) == 0xA9)) {
            separator = true;
            skip = 2;
        }
        if (separator || ch == ' ') {
            pending_space = !out.empty();
            i += skip;
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

std::string text_field(const json& object, const char* key, std::size_t max_bytes) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) return {};
    return truncate_utf8_prefix(single_line(it->get<std::string>()), max_bytes);
}

std::string path_field(const json& object, const char* key) {
    std::string path = text_field(object, key, kMaxPathBytes);
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

bool bool_field(const json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_boolean() && it->get<bool>();
}

void put_text(json& out, const char* key, const std::string& value) {
    if (!value.empty()) out[key] = value;
}

// Passive chat metadata needs only the site. The browser tool uses page_id
// when the user actually asks to inspect a page.
void put_browser_details(json& tab, const json& raw) {
    const auto it = raw.find("url");
    const std::string_view url = it != raw.end() && it->is_string()
        ? std::string_view(it->get_ref<const std::string&>()) : std::string_view{};
    if (!url.empty()) {
        const auto scheme = url.find("://");
        if (scheme != 4 && scheme != 5) return;
        auto authority = url.substr(scheme + 3);
        authority = authority.substr(0, authority.find_first_of("/?#"));
        const auto at = authority.rfind('@');
        if (at != std::string_view::npos) authority.remove_prefix(at + 1);
        if (authority.empty() || authority.size() > kMaxUrlBytes ||
            authority.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_:[]")
                != std::string_view::npos) return;
        const auto origin = std::string(url.substr(0, scheme + 3)) + std::string(authority) + "/";
        if (!utils::is_valid_http_base_url(origin, true, true)) return;
        tab["url"] = origin;
    }
    const auto title = text_field(raw, "title", kMaxTitleBytes);
    const auto colon = title.find(':');
    const auto space = title.find(' ');
    if (title.empty() || url.find(title) != std::string_view::npos ||
        title.find("://") != std::string::npos ||
        (colon < space && colon + 1 < title.size() && title[colon + 1] != ' ') ||
        (space == std::string::npos && title.find_first_of("?#") != std::string::npos)) return;
    tab["title"] = title;
}

std::optional<json> sanitize_tab(const json& raw) {
    if (!raw.is_object()) return std::nullopt;
    const std::string kind = text_field(raw, "kind", 32);
    json tab{{"kind", kind}};
    if (kind == "file") {
        put_text(tab, "path", path_field(raw, "path"));
        put_text(tab, "root", path_field(raw, "root"));
        if (bool_field(raw, "unsaved")) tab["unsaved"] = true;
    } else if (kind == "terminal") {
        put_text(tab, "pty_id", text_field(raw, "pty_id", kMaxIdBytes));
        put_text(tab, "title", text_field(raw, "title", kMaxTitleBytes));
        if (bool_field(raw, "exited")) tab["exited"] = true;
    } else if (kind == "browser") {
        put_text(tab, "page_id", text_field(raw, "page_id", kMaxIdBytes));
        put_browser_details(tab, raw);
    } else if (kind == "changes") {
        const std::string scope = text_field(raw, "scope", 16);
        tab["scope"] = scope == "git" ? "git" : "session";
        put_text(tab, "root", path_field(raw, "root"));
        put_text(tab, "base", text_field(raw, "base", kMaxTitleBytes));
        put_text(tab, "file", path_field(raw, "file"));
        const auto count = raw.find("file_count");
        if (count != raw.end() && count->is_number_integer() && count->get<std::int64_t>() >= 0) {
            tab["file_count"] = std::min<std::int64_t>(count->get<std::int64_t>(), 1000000);
        }
    } else if (kind == "tasks") {
        put_text(tab, "task_id", text_field(raw, "task_id", kMaxIdBytes));
    } else if (kind == "simulator") {
        put_text(tab, "title", text_field(raw, "title", kMaxTitleBytes));
        put_text(tab, "udid", text_field(raw, "udid", kMaxIdBytes));
    } else if (kind != "side_chat" && kind != "new_tab") {
        return std::nullopt;
    }
    if (bool_field(raw, "window")) tab["window"] = true;
    return tab;
}

std::string lower_ascii(std::string value) {
    for (auto& ch : value) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

bool is_drive_or_unc(const std::string& path) {
    return path.rfind("//", 0) == 0 ||
           (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':');
}

// 工作目录里的文件写相对路径;别处的保持绝对路径。Windows 路径比较不分大小写。
std::string display_path(const std::string& path, std::string cwd) {
    std::replace(cwd.begin(), cwd.end(), '\\', '/');
    while (cwd.size() > 1 && cwd.back() == '/') cwd.pop_back();
    if (cwd.empty() || path.size() <= cwd.size() + 1 || path[cwd.size()] != '/') return path;
    const std::string head = path.substr(0, cwd.size());
    const bool same = is_drive_or_unc(cwd) ? lower_ascii(head) == lower_ascii(cwd) : head == cwd;
    return same ? path.substr(cwd.size() + 1) : path;
}

std::string quoted(const std::string& value) {
    return json(value).dump();
}

std::string lower_extension(const std::string& path) {
    const auto slash = path.find_last_of('/');
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
    return lower_ascii(path.substr(dot));
}

} // namespace

std::optional<json> sanitize_snapshot(const json& raw) {
    if (!raw.is_object()) return std::nullopt;
    const std::string panel = text_field(raw, "panel", 16);
    std::int64_t active = -1;
    const auto active_it = raw.find("active");
    if (active_it != raw.end() && active_it->is_number_integer()) {
        active = active_it->get<std::int64_t>();
    }
    json tabs = json::array();
    std::int64_t sanitized_active = -1;
    const auto tabs_it = raw.find("tabs");
    if (tabs_it != raw.end() && tabs_it->is_array()) {
        for (std::size_t i = 0; i < tabs_it->size() && tabs.size() < kMaxTabs; ++i) {
            auto tab = sanitize_tab((*tabs_it)[i]);
            if (!tab) continue;
            if (static_cast<std::int64_t>(i) == active) {
                sanitized_active = static_cast<std::int64_t>(tabs.size());
            }
            tabs.push_back(std::move(*tab));
        }
    }
    json out{
        {"panel", panel == "window" || panel == "shown" ? panel : std::string("hidden")},
        {"active", sanitized_active},
        {"visible", sanitized_active >= 0 && bool_field(raw, "visible")},
        {"tabs", std::move(tabs)},
    };
    return out;
}

std::string tab_label(const json& tab) {
    const std::string kind = tab.value("kind", std::string{});
    if (kind == "file") {
        const auto extension = lower_extension(tab.value("path", std::string{}));
        if (extension == ".pptx") return "slide deck";
        if (extension == ".docx") return "Word document";
        return extension == ".xlsx" || extension == ".xlsm" ? "Excel workbook" : "file";
    }
    if (kind == "changes") {
        return tab.value("scope", std::string{}) == "git" ? "git changes" : "this session's changes";
    }
    if (kind == "side_chat") return "side chat";
    if (kind == "tasks") return "background tasks";
    if (kind == "simulator") return "iOS simulator";
    if (kind == "new_tab") return "new tab page";
    if (kind == "browser") return "browser page";
    return kind;
}

std::string brief(const json& snapshot, const std::string& cwd) {
    if (!snapshot.is_object() || !snapshot.value("visible", false)) return kNothingVisible;
    const auto active = snapshot.value("active", static_cast<std::int64_t>(-1));
    const auto tabs = snapshot.find("tabs");
    if (tabs == snapshot.end() || !tabs->is_array() || active < 0 ||
        active >= static_cast<std::int64_t>(tabs->size())) {
        return kNothingVisible;
    }
    const json& tab = (*tabs)[static_cast<std::size_t>(active)];
    const std::string kind = tab.value("kind", std::string{});
    std::string out = tab_label(tab);
    if (kind == "file") {
        const std::string path = tab.value("path", std::string{});
        out = path.empty() ? std::string("file browser (no file selected)")
                           : out + " " + quoted(display_path(path, cwd));
    } else if (kind == "terminal") {
        const std::string id = tab.value("pty_id", std::string{});
        if (!id.empty()) out += " " + quoted(id);
    } else if (kind == "browser") {
        const std::string id = tab.value("page_id", std::string{});
        if (!id.empty()) out += " " + quoted(id);
    } else if (kind == "simulator") {
        const std::string id = tab.value("udid", std::string{});
        if (!id.empty()) out += " " + quoted(id);
    }
    if (tab.value("window", false)) out += " (panel pulled out into a separate window)";
    return out;
}

std::string announcement_for(const std::string& current_brief,
                             const std::string& announced,
                             bool force) {
    if (current_brief.empty()) return {};
    if (current_brief == kNothingVisible && announced.empty()) return {};
    if (!force && current_brief == announced) return {};
    const std::string what = current_brief == kNothingVisible
        ? std::string("no tab was visible in the detail panel beside the chat")
        : "the detail panel beside the chat showed " + current_brief;
    return "[Detail panel: when the user sent this message, " + what +
           ". Automatic UI note, not part of the request; it replaces earlier detail panel notes.]";
}

json message_metadata(const json& snapshot, const std::string& brief_text, bool announced) {
    return json{
        {"snapshot", snapshot},
        {"brief", brief_text},
        {"announced", announced},
    };
}

void Tracker::observe(const ChatMessage& message) {
    if (message.role != "user") return;
    const auto it = message.metadata.is_object() ? message.metadata.find(kMetadataKey)
                                                 : message.metadata.end();
    if (message.metadata.is_object() && it != message.metadata.end() && it->is_object()) {
        const auto snapshot = it->find("snapshot");
        if (snapshot != it->end() && snapshot->is_object()) {
            state_.snapshot = *sanitize_snapshot(*snapshot);
            state_.as_of = message.timestamp;
            state_.current = true;
        }
        const auto brief_it = it->find("brief");
        if (it->value("announced", false) && brief_it != it->end() && brief_it->is_string()) {
            state_.announced = brief_it->get<std::string>();
        }
        return;
    }
    if (is_real_user_message(message)) state_.current = false;
}

void Tracker::rescan(const std::vector<ChatMessage>& messages) {
    state_ = State{};
    for (const auto& message : messages) observe(message);
}

} // namespace acecode::detail_panel
