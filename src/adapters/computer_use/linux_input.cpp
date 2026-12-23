#include "linux_native.hpp"
#include "linux_keyboard.hpp"
#include "linux_ime.hpp"
#include "coordinate_transform.hpp"
#include "surface_policy.hpp"

#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace acecode::computer_use::linux_x11 {
namespace {
constexpr double kScrollPixelsPerDetent = 50.0;
constexpr int kMaxScrollDetents = 200;
constexpr int kTypeDelayMs = 8;
constexpr int kUnicodeMapSettleMs = 35;
constexpr int kUnicodeKeyDelayMs = 6;
constexpr int kUnicodeProcessSettleMs = 60;
std::atomic<bool> g_cancelled{false};
static_assert(std::atomic<bool>::is_always_lock_free, "request_cancel() runs in a signal handler");

struct InputState {
    std::set<unsigned int> keys;
    std::set<unsigned int> buttons;
};
InputState& held_input() {
    static InputState state;
    return state;
}

void release_held(X11State& state) {
    auto& held = held_input();
    if (state.display && state.has_xtest) {
        for (const auto key : held.keys) XTestFakeKeyEvent(state.display, key, False, CurrentTime);
        for (const auto button : held.buttons) XTestFakeButtonEvent(state.display, button, False, CurrentTime);
        XSync(state.display, False);
    }
    held.keys.clear();
    held.buttons.clear();
}

struct ReleaseGuard {
    X11State& state;
    ~ReleaseGuard() { release_held(state); }
};

double number(const json& request, const char* key) {
    const auto value = request.find(key);
    if (value == request.end() || !value->is_number() || !std::isfinite(value->get<double>()))
        throw Error("invalid_argument", std::string(key) + " must be a finite number.");
    return value->get<double>();
}

std::string required_string(const json& request, const char* key, std::size_t maximum = 16384) {
    if (!request.contains(key) || !request[key].is_string())
        throw Error("invalid_argument", std::string(key) + " must be a string.");
    auto value = request[key].get<std::string>();
    if (value.empty() || value.size() > maximum || value.find('\0') != std::string::npos)
        throw Error("invalid_argument", std::string(key) + " is empty or exceeds its allowed size.");
    return value;
}

std::size_t selected_surface_index(const json& request, const Observation& observation) {
    if (request.contains("screenshot_id")) {
        if (!request["screenshot_id"].is_string()) throw Error("invalid_screenshot", "screenshot_id must be a string.");
        const auto id = request["screenshot_id"].get<std::string>();
        for (std::size_t i = 0; i < observation.surfaces.size(); ++i)
            if (!id.empty() && observation.surfaces[i].screenshot_id == id) return i;
        throw Error("stale_screenshot", "Screenshot does not belong to this observation.");
    }
    if (observation.surfaces.size() != 1 || observation.surfaces[0].screenshot_id.empty())
        throw Error("screenshot_required", "Specify the exact screenshot_id for coordinate actions.");
    return 0;
}

std::pair<int, int> coordinate(const json& request, const char* xkey, const char* ykey, const Surface& surface) {
    if (surface.screenshot_id.empty())
        throw Error("screenshot_required", "Coordinate actions require an observation with a screenshot.");
    const auto mapped = coordinate_transform::screenshot_to_desktop(number(request, xkey), number(request, ykey),
        {surface.window.rect.left, surface.window.rect.top, surface.window.rect.right, surface.window.rect.bottom},
        surface.width, surface.height);
    if (!mapped) throw Error("invalid_coordinate", "Coordinates are outside the returned screenshot.");
    return {mapped->x, mapped->y};
}

Element& selected_element(const json& request, Observation& observation) {
    if (!request.contains("element_index") || !request["element_index"].is_number_integer())
        throw Error("invalid_element", "Use an element_index from this observation.");
    const auto index = request["element_index"].get<std::int64_t>();
    if (index < 0 || static_cast<std::size_t>(index) >= observation.elements.size())
        throw Error("invalid_element", "Unknown element index.");
    auto& element = observation.elements[static_cast<std::size_t>(index)];
    verify_element(element, request, observation);
    return element;
}

bool send_key(X11State& state, unsigned int keycode, bool down) {
    if (!state.display || !state.has_xtest) throw Error("input_unavailable", "The XTest extension is required for keyboard input.");
    if (!XTestFakeKeyEvent(state.display, keycode, down ? True : False, CurrentTime))
        throw Error("input_failed", "XTest could not send the key event.");
    if (down) held_input().keys.insert(keycode);
    else held_input().keys.erase(keycode);
    return true;
}

void send_motion(X11State& state, int x, int y) {
    if (!state.display || !state.has_xtest) throw Error("input_unavailable", "The XTest extension is required for pointer input.");
    if (!XTestFakeMotionEvent(state.display, state.screen, x, y, CurrentTime))
        throw Error("input_failed", "XTest could not move the pointer.");
}

bool send_button(X11State& state, unsigned int button, bool down) {
    if (!state.display || !state.has_xtest) throw Error("input_unavailable", "The XTest extension is required for pointer input.");
    if (!XTestFakeButtonEvent(state.display, button, down ? True : False, CurrentTime))
        throw Error("input_failed", "XTest could not send the button event.");
    if (down) held_input().buttons.insert(button);
    else held_input().buttons.erase(button);
    return true;
}

void keyboard_feedback(const Observation& observation, PointerOverlay& overlay) {
    if (!observation.has_focus_rect || !valid_rect(observation.focus_rect)) return;
    const int x = (observation.focus_rect.left + observation.focus_rect.right) / 2;
    const int y = (observation.focus_rect.top + observation.focus_rect.bottom) / 2;
    for (const auto& surface : observation.surfaces) {
        if (x < surface.window.rect.left || x >= surface.window.rect.right ||
            y < surface.window.rect.top || y >= surface.window.rect.bottom) continue;
        try {
            // validate_hit needs the state; the overlay is updated by the caller
            // after the action is authorized, so only verify geometry here.
            overlay.show(x, y);
            return;
        } catch (...) {
            return;
        }
    }
}

void feedback_at_rect(const Rect& rect, const Surface& surface, X11State& state,
                      const Observation& observation, PointerOverlay& overlay, bool pressed) {
    const int x = (rect.left + rect.right) / 2;
    const int y = (rect.top + rect.bottom) / 2;
    if (x < surface.window.rect.left || x >= surface.window.rect.right ||
        y < surface.window.rect.top || y >= surface.window.rect.bottom) return;
    try {
        validate_hit(state, x, y, surface, observation);
        overlay.show(x, y, pressed);
    } catch (const Error&) {
        // A visual failure after input must not invite repeating the action.
    }
}

std::vector<std::uint32_t> decode_utf8(const std::string& text) {
    std::vector<std::uint32_t> result;
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        std::uint32_t code = 0;
        std::size_t length = 0;
        if (c < 0x80) { code = c; length = 1; }
        else if ((c & 0xe0) == 0xc0) { code = c & 0x1f; length = 2; }
        else if ((c & 0xf0) == 0xe0) { code = c & 0x0f; length = 3; }
        else if ((c & 0xf8) == 0xf0) { code = c & 0x07; length = 4; }
        else throw Error("invalid_text", "Text must contain valid UTF-8.");
        if (i + length > text.size()) throw Error("invalid_text", "Text must contain valid UTF-8.");
        for (std::size_t j = 1; j < length; ++j) {
            const auto continuation = static_cast<unsigned char>(text[i + j]);
            if ((continuation & 0xc0) != 0x80) throw Error("invalid_text", "Text must contain valid UTF-8.");
            code = (code << 6) | (continuation & 0x3f);
        }
        const bool overlong = (length == 2 && code < 0x80) || (length == 3 && code < 0x800) ||
            (length == 4 && code < 0x10000);
        if (overlong || (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
            throw Error("invalid_text", "Text must contain valid UTF-8.");
        result.push_back(code);
        i += length;
    }
    return result;
}

unsigned long unicode_keysym(std::uint32_t code) {
    if (code == '\n' || code == '\r') return XK_Return;
    if (code == '\t') return XK_Tab;
    if (code < 0x20 || code == 0x7f) throw Error("invalid_text", "Control characters other than newline and tab are not supported.");
    if (code <= 0xff) return code;
    return 0x01000000UL | code;
}

struct DirectKey {
    unsigned int keycode = 0;
    bool shift = false;
};

using DirectKeyMap = std::unordered_map<KeySym, DirectKey>;

// Symbols the active layout types with at most Shift. AltGr levels and other
// layout groups are deliberately absent: XTest sends bare keycodes, so using
// their key would type another character (AltGr+Q is "@" on a German layout).
// Those symbols go through a temporary keycode instead.
DirectKeyMap build_direct_keymap(X11State& state) {
    DirectKeyMap result;
    XkbStateRec active{};
    if (!state.has_xkb || XkbGetState(state.display, XkbUseCoreKbd, &active) != Success) return result;
    XkbDescPtr map = XkbGetMap(state.display, XkbAllClientInfoMask, XkbUseCoreKbd);
    if (!map) return result;
    for (int code = map->min_key_code; code <= map->max_key_code; ++code) {
        const int groups = XkbKeyNumGroups(map, code);
        if (groups <= 0) continue;
        // Keys such as Return define a single group whatever layout is active.
        const int group = active.group < groups ? active.group : 0;
        const int levels = std::min<int>(XkbKeyGroupWidth(map, code, group), 2);
        for (int level = 0; level < levels; ++level) {
            const KeySym keysym = XkbKeySymEntry(map, code, level, group);
            if (keysym == NoSymbol) continue;
            // The first key wins when several produce the same symbol.
            result.emplace(keysym, DirectKey{static_cast<unsigned int>(code), level == 1});
        }
    }
    XkbFreeKeyboard(map, 0, True);
    return result;
}

bool find_direct_key(const DirectKeyMap& direct, KeySym keysym, DirectKey& result) {
    const auto found = direct.find(keysym);
    if (found == direct.end()) return false;
    result = found->second;
    return true;
}

void send_direct_key(X11State& state, DirectKey key, unsigned int shift_code) {
    if (key.shift) {
        if (!shift_code) throw Error("invalid_key", "The Shift modifier is unavailable in the current keyboard layout.");
        send_key(state, shift_code, true);
    }
    send_key(state, key.keycode, true);
    send_key(state, key.keycode, false);
    if (key.shift) send_key(state, shift_code, false);
    XSync(state.display, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(kTypeDelayMs));
}

struct KeyMapSlot {
    unsigned int keycode = 0;
    int per_keycode = 0;
    std::vector<KeySym> original;
};

std::vector<KeyMapSlot> reserve_spare_keycodes(X11State& state, std::size_t limit) {
    int min_code = 0, max_code = 0;
    XDisplayKeycodes(state.display, &min_code, &max_code);
    int per_keycode = 0;
    KeySym* probe = XGetKeyboardMapping(state.display, static_cast<KeyCode>(min_code), 1, &per_keycode);
    if (probe) XFree(probe);
    if (per_keycode <= 0) return {};
    std::vector<KeyMapSlot> result;
    for (int code = std::max(8, min_code); code <= max_code && result.size() < limit; ++code) {
        int count = 0;
        KeySym* mapping = XGetKeyboardMapping(state.display, static_cast<KeyCode>(code), 1, &count);
        if (!mapping) continue;
        bool unused = true;
        std::vector<KeySym> original(mapping, mapping + count);
        XFree(mapping);
        for (const auto keysym : original) if (keysym != NoSymbol) { unused = false; break; }
        if (unused) result.push_back(KeyMapSlot{static_cast<unsigned int>(code), count, std::move(original)});
    }
    return result;
}

// The keyboard map belongs to the whole desktop: put borrowed keycodes back
// even when typing fails or is cancelled halfway.
struct BorrowedKeycodes {
    X11State& state;
    std::vector<KeyMapSlot> slots;
    std::size_t mapped = 0;

    void restore() {
        if (!mapped) return;
        for (std::size_t i = 0; i < mapped; ++i)
            XChangeKeyboardMapping(state.display, static_cast<int>(slots[i].keycode), slots[i].per_keycode,
                                   slots[i].original.data(), 1);
        mapped = 0;
        XSync(state.display, False);
    }
    ~BorrowedKeycodes() {
        if (!mapped) return;
        // Typing stopped halfway: let clients translate the last keys first.
        std::this_thread::sleep_for(std::chrono::milliseconds(kUnicodeProcessSettleMs));
        restore();
    }
};

// Caps Lock would swap the case of everything typed; put it back afterwards.
struct CapsLockPause {
    X11State& state;
    bool paused = false;

    explicit CapsLockPause(X11State& value) : state(value) {
        XkbStateRec active{};
        if (!state.has_xkb || XkbGetState(state.display, XkbUseCoreKbd, &active) != Success ||
            !(active.locked_mods & LockMask)) return;
        paused = XkbLockModifiers(state.display, XkbUseCoreKbd, LockMask, 0) != 0;
        XSync(state.display, False);
    }
    ~CapsLockPause() {
        if (!paused) return;
        XkbLockModifiers(state.display, XkbUseCoreKbd, LockMask, LockMask);
        XSync(state.display, False);
    }
};

void type_unicode(X11State& state, const std::string& text) {
    if (!state.display || !state.has_xtest)
        throw Error("input_unavailable", "The XTest extension is required for text input.");
    const auto decoded = decode_utf8(text);
    if (decoded.empty()) return;
    std::vector<std::uint32_t> codes;
    codes.reserve(decoded.size());
    for (std::size_t i = 0; i < decoded.size(); ++i) {
        if (decoded[i] == '\r' && i + 1 < decoded.size() && decoded[i + 1] == '\n') continue;
        (void)unicode_keysym(decoded[i]);
        codes.push_back(decoded[i]);
    }
    if (codes.empty()) return;

    ImeGuard ime_guard;
    CapsLockPause caps_lock(state);
    const auto direct = build_direct_keymap(state);
    const auto shift_code = static_cast<unsigned int>(XKeysymToKeycode(state.display, XK_Shift_L));
    const auto deadline = Clock::now() + kTypingBudget;
    BorrowedKeycodes borrowed{state, {}, 0};
    auto& slots = borrowed.slots;

    std::size_t index = 0;
    while (index < codes.size()) {
        check_typing_budget(deadline, index, codes.size());
        const auto keysym = unicode_keysym(codes[index]);
        DirectKey direct_key;
        if (find_direct_key(direct, keysym, direct_key)) {
            send_direct_key(state, direct_key, shift_code);
            ++index;
            continue;
        }
        if (slots.empty()) {
            slots = reserve_spare_keycodes(state, 64);
            if (slots.empty())
                throw Error("input_failed", "No spare X11 keycode is available for Unicode text input.");
        }
        std::vector<unsigned int> chunk_keycodes;
        std::vector<KeySym> chunk_keysyms;
        std::size_t chunk_codepoints = 0;
        while (index + chunk_codepoints < codes.size()) {
            const auto chunk_keysym = unicode_keysym(codes[index + chunk_codepoints]);
            DirectKey ignored;
            if (find_direct_key(direct, chunk_keysym, ignored)) break;
            std::size_t slot_index = chunk_keysyms.size();
            for (std::size_t i = 0; i < chunk_keysyms.size(); ++i)
                if (chunk_keysyms[i] == chunk_keysym) { slot_index = i; break; }
            if (slot_index == chunk_keysyms.size()) {
                if (chunk_keysyms.size() >= slots.size()) break;
                chunk_keysyms.push_back(chunk_keysym);
            }
            chunk_keycodes.push_back(slots[slot_index].keycode);
            ++chunk_codepoints;
        }
        if (chunk_keycodes.empty())
            throw Error("input_failed", "Unicode input could not be chunked.");
        for (std::size_t slot_index = 0; slot_index < chunk_keysyms.size(); ++slot_index) {
            auto& slot = slots[slot_index];
            std::vector<KeySym> mapping(slot.original.size(), chunk_keysyms[slot_index]);
            borrowed.mapped = slot_index + 1;
            XChangeKeyboardMapping(state.display, static_cast<int>(slot.keycode), slot.per_keycode,
                                   mapping.data(), 1);
        }
        XSync(state.display, False);
        std::this_thread::sleep_for(std::chrono::milliseconds(kUnicodeMapSettleMs));
        for (std::size_t sent = 0; sent < chunk_keycodes.size(); ++sent) {
            check_typing_budget(deadline, index + sent, codes.size());
            const auto keycode = chunk_keycodes[sent];
            send_key(state, keycode, true);
            send_key(state, keycode, false);
            XSync(state.display, False);
            std::this_thread::sleep_for(std::chrono::milliseconds(kUnicodeKeyDelayMs));
        }
        // Clients translate the delivered keycode using the current keymap, so
        // keep the temporary mapping in place until they have processed input.
        std::this_thread::sleep_for(std::chrono::milliseconds(kUnicodeProcessSettleMs));
        borrowed.restore();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        index += chunk_codepoints;
    }
}

} // namespace

void revoke_input(X11State& state) { release_held(state); }

void request_cancel() noexcept { g_cancelled.store(true, std::memory_order_relaxed); }

void throw_if_cancelled() {
    if (g_cancelled.load(std::memory_order_relaxed))
        throw Error("cancelled", "Desktop control was revoked while sending input.");
}

void check_typing_budget(Clock::time_point deadline, std::size_t typed, std::size_t total) {
    throw_if_cancelled();
    if (Clock::now() < deadline) return;
    throw Error("input_incomplete", "Typed the first " + std::to_string(typed) + " of " + std::to_string(total) +
        " characters before the time limit. Observe again, then type only the remaining text.");
}

void input_action(const std::string& action, const json& request, X11State& state,
                  Observation& observation, PointerOverlay& overlay) {
    state.ensure_ok();
    if (action == "set_value" || action == "perform_secondary_action") {
        check_focus(state, observation, false);
        auto& element = selected_element(request, observation);
        const auto& surface = observation.surfaces.at(element.surface);
        if (action == "set_value") {
            if (!request.contains("value") || !request["value"].is_string() ||
                request["value"].get_ref<const std::string&>().size() > 16384)
                throw Error("invalid_argument", "value must be a string of at most 16 KiB.");
            set_element_value(element, request["value"].get<std::string>());
            feedback_at_rect(element.rect, surface, state, observation, overlay, false);
        } else {
            const auto secondary = required_string(request, "secondary_action", 80);
            perform_element_action(element, secondary, state, observation);
            feedback_at_rect(element.rect, surface, state, observation, overlay, true);
        }
        return;
    }
    if (!state.has_xtest)
        throw Error("input_unavailable", "The XTest extension is required for Computer Use input.");
    if (action == "type_text" || action == "press_key") check_focus(state, observation, true);
    else check_focus(state, observation, false);
    ReleaseGuard release_guard{state};

    if (action == "press_key") {
        const auto chord = linux_keyboard::parse_key_chord(required_string(request, "key", 256));
        if (!chord) throw Error("invalid_key", chord.error);
        std::vector<unsigned int> modifier_codes;
        for (const auto modifier : chord.modifiers) {
            const auto code = XKeysymToKeycode(state.display, static_cast<KeySym>(modifier));
            if (!code) throw Error("invalid_key", "Modifier key is unavailable in the current keyboard layout.");
            modifier_codes.push_back(code);
        }
        const auto key_code = XKeysymToKeycode(state.display, static_cast<KeySym>(chord.key));
        if (!key_code) throw Error("invalid_key", "Key is unavailable in the current keyboard layout. Use type_text for text.");
        keyboard_feedback(observation, overlay);
        for (const auto code : modifier_codes) send_key(state, code, true);
        send_key(state, key_code, true);
        send_key(state, key_code, false);
        for (auto it = modifier_codes.rbegin(); it != modifier_codes.rend(); ++it) send_key(state, *it, false);
        XSync(state.display, False);
        release_held(state);
        return;
    }
    if (action == "type_text") {
        const auto text = required_string(request, "text", 16384);
        keyboard_feedback(observation, overlay);
        type_unicode(state, text);
        release_held(state);
        return;
    }
    Element* element = nullptr;
    if (request.contains("element_index")) {
        if (action != "click" || request.contains("x") || request.contains("y"))
            throw Error("invalid_argument", "Choose an element index or coordinates, not both.");
        element = &selected_element(request, observation);
    }
    const auto surface_index = element ? element->surface : selected_surface_index(request, observation);
    const auto& surface = observation.surfaces.at(surface_index);
    if (action == "click") {
        std::pair<int, int> point;
        if (element) point = {(element->rect.left + element->rect.right) / 2,
                              (element->rect.top + element->rect.bottom) / 2};
        else point = coordinate(request, "x", "y", surface);
        validate_hit(state, point.first, point.second, surface, observation);
        auto button_name = request.value("mouse_button", std::string("left"));
        unsigned int button = 1;
        if (button_name == "left" || button_name == "l") button = 1;
        else if (button_name == "middle" || button_name == "m") button = 2;
        else if (button_name == "right" || button_name == "r") button = 3;
        else throw Error("invalid_button", "mouse_button must be left, right, or middle.");
        int count = 1;
        if (request.contains("click_count")) {
            if (!request["click_count"].is_number_integer()) throw Error("invalid_count", "click_count must be 1 or 2.");
            count = request["click_count"].get<int>();
        }
        if (count != 1 && count != 2) throw Error("invalid_count", "click_count must be 1 or 2.");
        send_motion(state, point.first, point.second);
        for (int i = 0; i < count; ++i) {
            send_button(state, button, true);
            send_button(state, button, false);
            if (i + 1 < count) std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        XSync(state.display, False);
        release_held(state);
        overlay.show(point.first, point.second, true);
        return;
    }
    if (action == "scroll") {
        const auto point = coordinate(request, "x", "y", surface);
        validate_hit(state, point.first, point.second, surface, observation);
        const double dx = number(request, "scrollX");
        const double dy = number(request, "scrollY");
        if (std::abs(dx) > 10000 || std::abs(dy) > 10000)
            throw Error("invalid_argument", "Scroll deltas must be between -10000 and 10000.");
        const auto detents = [](double delta) -> int {
            if (delta == 0) return 0;
            return std::min(kMaxScrollDetents, std::max(1, static_cast<int>(std::lround(std::abs(delta) / kScrollPixelsPerDetent))));
        };
        const int horizontal = detents(dx), vertical = detents(dy);
        if (horizontal + vertical > kMaxScrollDetents)
            throw Error("invalid_argument", "Scroll request exceeds the per-action detent limit.");
        send_motion(state, point.first, point.second);
        const auto wheel = [&](double delta, int count, unsigned int positive, unsigned int negative) {
            if (!count) return;
            const unsigned int button = delta > 0 ? positive : negative;
            for (int i = 0; i < count; ++i) {
                XTestFakeButtonEvent(state.display, button, True, CurrentTime);
                XTestFakeButtonEvent(state.display, button, False, CurrentTime);
            }
            XSync(state.display, False);
        };
        wheel(dx, horizontal, 7, 6);
        wheel(dy, vertical, 5, 4);
        overlay.show(point.first, point.second, false);
        return;
    }
    if (action == "drag") {
        const auto from = coordinate(request, "from_x", "from_y", surface);
        const auto to = coordinate(request, "to_x", "to_y", surface);
        validate_hit(state, from.first, from.second, surface, observation);
        validate_hit(state, to.first, to.second, surface, observation);
        send_motion(state, from.first, from.second);
        send_button(state, 1, true);
        for (int step = 1; step <= 24; ++step) {
            const int x = from.first + (to.first - from.first) * step / 24;
            const int y = from.second + (to.second - from.second) * step / 24;
            throw_if_cancelled();
            send_motion(state, x, y);
            XSync(state.display, False);
            overlay.show(x, y, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        send_button(state, 1, false);
        XSync(state.display, False);
        release_held(state);
        overlay.show(to.first, to.second, false);
        return;
    }
    throw Error("unsupported_action", "Unknown Computer Use input action.");
}
} // namespace acecode::computer_use::linux_x11
