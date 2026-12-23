#pragma once

#ifdef __linux__
#include <X11/keysym.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace acecode::computer_use::linux_keyboard {

struct KeyChord {
    unsigned long key = 0;
    std::vector<unsigned long> modifiers;
    std::string error;
    explicit operator bool() const { return error.empty(); }
};

namespace detail {
inline std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

inline std::optional<unsigned long> named_key(const std::string& token) {
    static const std::pair<const char*, unsigned long> table[] = {
        {"enter", XK_Return}, {"return", XK_Return}, {"tab", XK_Tab}, {"space", XK_space},
        {"escape", XK_Escape}, {"esc", XK_Escape}, {"backspace", XK_BackSpace}, {"back", XK_BackSpace},
        {"delete", XK_Delete}, {"del", XK_Delete}, {"insert", XK_Insert},
        {"home", XK_Home}, {"end", XK_End}, {"pageup", XK_Page_Up}, {"page_up", XK_Page_Up}, {"prior", XK_Prior},
        {"pagedown", XK_Page_Down}, {"page_down", XK_Page_Down}, {"next", XK_Next},
        {"left", XK_Left}, {"arrowleft", XK_Left}, {"right", XK_Right}, {"arrowright", XK_Right},
        {"up", XK_Up}, {"arrowup", XK_Up}, {"down", XK_Down}, {"arrowdown", XK_Down},
        {"capslock", XK_Caps_Lock}, {"caps_lock", XK_Caps_Lock}, {"numlock", XK_Num_Lock},
        {"scrolllock", XK_Scroll_Lock}, {"print", XK_Print}, {"menu", XK_Menu},
        {"period", XK_period}, {"greater", XK_greater}, {".", XK_period}, {">", XK_period},
        {"comma", XK_comma}, {"less", XK_less}, {",", XK_comma}, {"<", XK_comma},
        {"minus", XK_minus}, {"underscore", XK_underscore}, {"-", XK_minus}, {"_", XK_minus},
        {"equal", XK_equal}, {"plus", XK_KP_Add}, {"=", XK_equal}, {"+", XK_plus},
        {"semicolon", XK_semicolon}, {"colon", XK_colon}, {";", XK_semicolon}, {":", XK_semicolon},
        {"slash", XK_slash}, {"question", XK_question}, {"/", XK_slash}, {"?", XK_slash},
        {"backslash", XK_backslash}, {"bar", XK_bar}, {"\\", XK_backslash}, {"|", XK_backslash},
        {"apostrophe", XK_apostrophe}, {"quotedbl", XK_quotedbl}, {"'", XK_apostrophe}, {"\"", XK_apostrophe},
        {"bracketleft", XK_bracketleft}, {"braceleft", XK_braceleft}, {"[", XK_bracketleft}, {"{", XK_bracketleft},
        {"bracketright", XK_bracketright}, {"braceright", XK_braceright}, {"]", XK_bracketright}, {"}", XK_bracketright},
        {"grave", XK_grave}, {"asciitilde", XK_asciitilde}, {"`", XK_grave}, {"~", XK_grave},
        {"kp_add", XK_KP_Add}, {"numpad_add", XK_KP_Add},
        {"kp_subtract", XK_KP_Subtract}, {"numpad_subtract", XK_KP_Subtract},
        {"kp_multiply", XK_KP_Multiply}, {"numpad_multiply", XK_KP_Multiply},
        {"kp_divide", XK_KP_Divide}, {"numpad_divide", XK_KP_Divide},
        {"kp_decimal", XK_KP_Decimal}, {"numpad_decimal", XK_KP_Decimal},
        {"kp_enter", XK_KP_Enter}, {"numpad_enter", XK_KP_Enter},
        {"kp_equal", XK_KP_Equal}, {"numpad_equal", XK_KP_Equal},
    };
    for (const auto& entry : table)
        if (token == entry.first) return entry.second;
    return std::nullopt;
}

inline const std::pair<const char*, unsigned long>* modifier_table(std::size_t& count) {
    static const std::pair<const char*, unsigned long> table[] = {
        {"ctrl", XK_Control_L}, {"control", XK_Control_L},
        {"control_l", XK_Control_L}, {"control_r", XK_Control_R},
        {"alt", XK_Alt_L}, {"alt_l", XK_Alt_L}, {"alt_r", XK_Alt_R}, {"option", XK_Alt_L},
        {"shift", XK_Shift_L}, {"shift_l", XK_Shift_L}, {"shift_r", XK_Shift_R},
        {"win", XK_Super_L}, {"super", XK_Super_L},
        {"super_l", XK_Super_L}, {"super_r", XK_Super_R},
        {"meta", XK_Super_L}, {"altgr", XK_ISO_Level3_Shift}, {"iso_level3_shift", XK_ISO_Level3_Shift},
    };
    count = sizeof(table) / sizeof(table[0]);
    return table;
}

inline std::optional<unsigned long> key_token(const std::string& token) {
    if (const auto found = named_key(token)) return *found;
    if (token.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(token[0]);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return static_cast<unsigned long>(c);
    }
    if (token.size() >= 2 && token.size() <= 3 && token[0] == 'f') {
        unsigned number = 0;
        for (std::size_t i = 1; i < token.size(); ++i) {
            if (token[i] < '0' || token[i] > '9') return std::nullopt;
            number = number * 10 + static_cast<unsigned>(token[i] - '0');
        }
        if (number >= 1 && number <= 24 && token == "f" + std::to_string(number))
            return XK_F1 + number - 1;
    }
    for (const std::string prefix : {"kp_", "numpad_"}) {
        if (token.size() == prefix.size() + 1 && token.compare(0, prefix.size(), prefix) == 0 &&
            token.back() >= '0' && token.back() <= '9')
            return XK_KP_0 + static_cast<unsigned long>(token.back() - '0');
    }
    return std::nullopt;
}
} // namespace detail

inline KeyChord parse_key_chord(const std::string& value) {
    KeyChord chord;
    if (value.empty() || value.size() > 160) {
        chord.error = "A key or chord is required.";
        return chord;
    }
    std::size_t modifier_count = 0;
    const auto* modifiers = detail::modifier_table(modifier_count);
    std::set<unsigned long> seen_modifiers;
    bool has_key = false;
    std::size_t begin = 0;
    while (begin < value.size()) {
        const auto end = value.find('+', begin);
        auto token = detail::lower(value.substr(begin, end == std::string::npos ? end : end - begin));
        if (token.empty()) {
            chord.error = "Empty chord component. Use the named Plus key.";
            return chord;
        }
        std::optional<unsigned long> modifier;
        for (std::size_t i = 0; i < modifier_count; ++i)
            if (token == modifiers[i].first) modifier = modifiers[i].second;
        if (modifier) {
            if (has_key || !seen_modifiers.insert(*modifier).second) {
                chord.error = "Duplicate or misplaced chord modifier.";
                return chord;
            }
            chord.modifiers.push_back(*modifier);
        } else {
            if (has_key) {
                chord.error = "A chord must have exactly one non-modifier key.";
                return chord;
            }
            const auto key = detail::key_token(token);
            if (!key) {
                chord.error = "Unknown key name.";
                return chord;
            }
            chord.key = *key;
            has_key = true;
        }
        if (end == std::string::npos) break;
        begin = end + 1;
        if (begin == value.size()) {
            chord.error = "A chord cannot end with a separator.";
            return chord;
        }
    }
    if (!has_key) {
        chord.error = "A chord requires a non-modifier key.";
        return chord;
    }
    return chord;
}
} // namespace acecode::computer_use::linux_keyboard
#endif
