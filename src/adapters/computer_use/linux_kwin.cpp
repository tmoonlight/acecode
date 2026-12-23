#include "linux_kwin.hpp"

#if defined(__linux__) && defined(ACECODE_HAS_KWIN_WAYLAND)

#include "linux_kwin_bridge.hpp"
#include "linux_ime.hpp"
#include "linux_keyboard.hpp"
#include "coordinate_transform.hpp"

#include <X11/keysym.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace acecode::computer_use::linux_x11 {
namespace {
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

std::string make_nonce() {
    std::random_device device;
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) out << std::setw(8) << device();
    return out.str();
}

std::string required_string(const json& request, const char* key, std::size_t maximum = 16384) {
    if (!request.contains(key) || !request[key].is_string())
        throw Error("invalid_argument", std::string(key) + " must be a string.");
    auto value = request[key].get<std::string>();
    if (value.empty() || value.size() > maximum || value.find('\0') != std::string::npos)
        throw Error("invalid_argument", std::string(key) + " is empty or exceeds its allowed size.");
    return value;
}

Window parse_window_id(const json& request) {
    if (!request.contains("window") || !request["window"].is_number_integer())
        throw Error("invalid_argument", "window must be an observed integer id.");
    const auto value = request["window"].get<std::int64_t>();
    if (value <= 0 || value > static_cast<std::int64_t>(UINT32_MAX))
        throw Error("invalid_argument", "Invalid window id.");
    return static_cast<Window>(value);
}

int parse_bool(const json& request, const char* key, int fallback) {
    if (!request.contains(key)) return fallback;
    if (!request[key].is_boolean()) throw Error("invalid_argument", std::string(key) + " must be a boolean.");
    return request[key].get<bool>() ? 1 : 0;
}

bool request_screenshot_id(const json& request) {
    return request.contains("screenshot_id") || request.contains("screenshotId");
}

std::string screenshot_id_value(const json& request) {
    const char* key = request.contains("screenshot_id") ? "screenshot_id" : "screenshotId";
    if (!request[key].is_string()) throw Error("invalid_screenshot", "screenshot_id must be a string.");
    auto value = request[key].get<std::string>();
    if (value.empty()) throw Error("invalid_screenshot", "screenshot_id must not be empty.");
    return value;
}

double number(const json& request, const char* key) {
    const auto value = request.find(key);
    if (value == request.end() || !value->is_number() || !std::isfinite(value->get<double>()))
        throw Error("invalid_argument", std::string(key) + " must be a finite number.");
    return value->get<double>();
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

unsigned long keysym_for_codepoint(std::uint32_t code) {
    if (code == '\n' || code == '\r') return XK_Return;
    if (code == '\t') return XK_Tab;
    if (code < 0x20 || code == 0x7f)
        throw Error("invalid_text", "Control characters other than newline and tab are not supported.");
    if (code <= 0xff) return code;
    return 0x01000000UL | code;
}

void sleep_ms(int milliseconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

void validate_identity(const WindowInfo& current, const WindowInfo& observed) {
    if (current.pid != observed.pid || current.process_start != observed.process_start ||
        current.executable != observed.executable || !same_rect(current.rect, observed.rect) ||
        !same_rect(current.client_rect, observed.client_rect) || current.minimized)
        throw Error("stale_surface", "An observed window moved, closed, minimized, or changed identity. Observe again.");
}

struct CaptureState {
    json warnings = json::array();
    std::size_t attachment_bytes = 0;
};
} // namespace

struct KWinBackend::Impl {
    X11State& accessibility_state;
    KWinBridge bridge;
    Observation observed;
    std::string nonce = make_nonce();
    std::uint64_t generation = 0;
    std::set<unsigned long> held_keys;
    std::set<unsigned int> held_buttons;

    explicit Impl(X11State& state) : accessibility_state(state) {}
    ~Impl() { release_held(); }

    void release_held() {
        try {
            for (const auto keysym : held_keys) bridge.key_keysym(keysym, false);
            for (const auto button : held_buttons) bridge.mouse_button(button, false);
        } catch (...) {
            // The Wayland connection may already be gone during shutdown.
        }
        held_keys.clear();
        held_buttons.clear();
    }

    struct ReleaseGuard {
        Impl& impl;
        ~ReleaseGuard() { impl.release_held(); }
    };

    bool available() const { return bridge.ok(); }

    WindowInfo require_window(Window id, bool allow_minimized = false) {
        auto info = bridge.find_window(id);
        if (!info) throw Error("window_unavailable", "Window is closed or unavailable. List windows and observe again.");
        if (!allow_minimized && info->minimized)
            throw Error("window_minimized", "Activate the minimized window before observing it.");
        return *info;
    }

    std::optional<WindowInfo> find_window(Window id) { return bridge.find_window(id); }

    json observe(const json& request) {
        observed = {};
        const auto window_id = parse_window_id(request);
        const bool include_screenshot = parse_bool(request, "include_screenshot", 1) != 0;
        const bool include_text = parse_bool(request, "include_text", 1) != 0;
        const auto info = require_window(window_id);
        Observation next;
        next.id = nonce + "-" + std::to_string(++generation);
        Surface surface;
        surface.window = info;
        surface.relation = "main";
        const auto size = image_size(rect_width(info.rect), rect_height(info.rect));
        surface.width = size.first;
        surface.height = size.second;
        if (surface.width <= 0 || surface.height <= 0)
            throw Error("invalid_capture_geometry", "The selected window has invalid dimensions.");
        next.surfaces.push_back(surface);
        json warnings = json::array();
        json output{{"window", describe_json(info)}, {"observation_id", next.id},
            {"coordinate_space", "screenshot_pixels"}, {"geometry", geometry_json(surface)},
            {"screenshots", json::array()}, {"surfaces", json::array()}, {"accessibility", nullptr},
            {"instruction", "Use this observation_id with the original window id for one action, then observe again. For multiple images, select screenshot_id explicitly. Each image and accessibility element has its own surface coordinates."}};
        json attachments = json::array();
        std::size_t attachment_bytes = 0;
        constexpr std::size_t max_attachment_bytes = 24 * 1024 * 1024;
        auto& current_surface = next.surfaces[0];
        json descriptor = geometry_json(current_surface);
        descriptor["window"] = static_cast<unsigned long>(current_surface.window.id);
        descriptor["relation"] = "main";
        descriptor["zIndex"] = 0;
        if (include_screenshot) {
            try {
                auto captured = bridge.capture_window(current_surface.window, next.id, 0);
                const int native_width = rect_width(current_surface.window.rect);
                const int native_height = rect_height(current_surface.window.rect);
                if (captured.width != native_width || captured.height != native_height)
                    throw Error("stale_surface", "Window geometry changed during capture. Observe again.");
                auto encoded = encode_capture_rgba(current_surface, captured.width, captured.height,
                    std::move(captured.rgba), "kwin_screenshot2", json{{"visible", false}}, next.id, 0);
                for (auto& item : encoded.descriptor.items()) descriptor[item.key()] = item.value();
                const auto bytes = encoded.attachment.value("data_url", std::string()).size();
                if (bytes > max_attachment_bytes - attachment_bytes)
                    throw Error("capture_budget", "Shared screenshot byte budget exhausted.");
                attachment_bytes += bytes;
                output["screenshots"].push_back(descriptor);
                attachments.push_back(std::move(encoded.attachment));
            } catch (const Error& error) {
                current_surface.screenshot_id.clear();
                descriptor["capture_error"] = error.what();
                descriptor["capture_error_code"] = error.code;
                warnings.push_back({{"window", static_cast<unsigned long>(current_surface.window.id)},
                    {"error", error.code}, {"message", error.what()}});
            }
        }
        output["surfaces"].push_back(std::move(descriptor));
        if (include_text) {
            json accessible{{"tree", ""}, {"elements", json::array()},
                {"selected_elements", json::array()}, {"truncated", false}};
            const auto deadline = Clock::now() + std::chrono::seconds(2);
            try {
                auto part = accessibility_for_surface(accessibility_state, current_surface, 0, next, deadline);
                accessible["tree"] = "Surface " + std::to_string(static_cast<unsigned long>(current_surface.window.id)) +
                    " screenshot=" + current_surface.screenshot_id + "\n" + part.value("tree", std::string());
                for (auto& element : part["elements"]) accessible["elements"].push_back(std::move(element));
                for (auto& selected : part["selected_elements"]) accessible["selected_elements"].push_back(std::move(selected));
                for (const char* key : {"focused_element", "selected_text", "document_text"})
                    if (part.contains(key)) accessible[key] = std::move(part[key]);
                accessible["truncated"] = part.value("truncated", false);
            } catch (const Error& error) {
                warnings.push_back({{"window", static_cast<unsigned long>(current_surface.window.id)},
                    {"accessibility_error", error.what()}});
            }
            output["accessibility"] = std::move(accessible);
        }
        if (include_screenshot && output["screenshots"].empty() && (!include_text || next.elements.empty()))
            throw Error("capture_unavailable",
                warnings.empty() || !warnings[0].is_object() || !warnings[0].contains("message")
                    ? "No requested surface could be captured and no readable accessibility observation is available. Expose the target and observe again."
                    : warnings[0]["message"].get<std::string>());
        const auto current = find_window(info.id);
        if (!current) throw Error("stale_window", "The observed window closed during observation. Observe again.");
        validate_identity(*current, info);
        if (!warnings.empty()) output["warnings"] = std::move(warnings);
        const auto active = bridge.active_window();
        next.foreground = active ? active->id : 0;
        next.focus = next.foreground;
        next.time = Clock::now();
        observed = std::move(next);
        return {{"success", true}, {"output", std::move(output)}, {"attachments", std::move(attachments)}};
    }

    void validate_observation(const json& request) {
        if (observed.id.empty())
            throw Error("stale_observation", "Observation is missing, expired, or already used. Get a new window state.");
        const auto id = required_string(request, "observation_id", 256);
        if (id != observed.id)
            throw Error("stale_observation", "Observation is missing, expired, or already used. Get a new window state.");
        observed.id.clear();
        const auto window_id = parse_window_id(request);
        if (observed.surfaces.empty() || window_id != observed.surfaces.front().window.id)
            throw Error("stale_observation", "Window id differs from the observed window. Observe again.");
        if (Clock::now() - observed.time > std::chrono::seconds(90))
            throw Error("stale_observation", "Target identity, geometry, or observation age changed. Get a new window state.");
        const auto current = find_window(window_id);
        if (!current) throw Error("stale_window", "The observed window is no longer available. Observe again.");
        validate_identity(*current, observed.surfaces.front().window);
        if (request_screenshot_id(request)) {
            const auto requested = screenshot_id_value(request);
            if (std::none_of(observed.surfaces.begin(), observed.surfaces.end(), [&](const Surface& surface) {
                    return !surface.screenshot_id.empty() && surface.screenshot_id == requested;
                }))
                throw Error("stale_screenshot", "Screenshot does not belong to this observation.");
        }
    }

    void check_focus(const Observation& observation) {
        bridge.refresh();
        const auto active = bridge.active_window();
        if (!active || observation.surfaces.empty() || active->id != observation.surfaces.front().window.id)
            throw Error("focus_changed", "The observed window group is not the active window. Activate and observe again.");
        if (active->minimized)
            throw Error("focus_changed", "Keyboard focus changed or is not observable. Activate the target and observe again.");
    }

    void validate_hit(int x, int y, const Surface& surface) {
        if (x < surface.window.rect.left || x >= surface.window.rect.right ||
            y < surface.window.rect.top || y >= surface.window.rect.bottom)
            throw Error("invalid_coordinate", "Target is outside the selected surface.");
    }

    void send_key(KeySym keysym, bool down) {
        bridge.key_keysym(static_cast<unsigned long>(keysym), down);
        if (down) held_keys.insert(static_cast<unsigned long>(keysym));
        else held_keys.erase(static_cast<unsigned long>(keysym));
    }

    void send_button(unsigned int button, bool down) {
        bridge.mouse_button(button, down);
        if (down) held_buttons.insert(button);
        else held_buttons.erase(button);
    }

    void type_text(const std::string& text) {
        const auto codes = decode_utf8(text);
        // Reject unsupported characters before any of the text is delivered.
        for (const auto code : codes) (void)keysym_for_codepoint(code);
        ImeGuard ime_guard;
        const auto deadline = Clock::now() + kTypingBudget;
        for (std::size_t i = 0; i < codes.size(); ++i) {
            check_typing_budget(deadline, i, codes.size());
            if (codes[i] == '\r' && i + 1 < codes.size() && codes[i + 1] == '\n') continue;
            const auto keysym = keysym_for_codepoint(codes[i]);
            send_key(keysym, true);
            sleep_ms(6);
            send_key(keysym, false);
            sleep_ms(12);
        }
    }

    void press_key(const std::string& text) {
        const auto chord = linux_keyboard::parse_key_chord(text);
        if (!chord) throw Error("invalid_key", chord.error);
        ImeGuard ime_guard;
        for (const auto modifier : chord.modifiers) {
            send_key(static_cast<KeySym>(modifier), true);
            sleep_ms(5);
        }
        send_key(static_cast<KeySym>(chord.key), true);
        sleep_ms(10);
        send_key(static_cast<KeySym>(chord.key), false);
        for (auto it = chord.modifiers.rbegin(); it != chord.modifiers.rend(); ++it) {
            send_key(static_cast<KeySym>(*it), false);
            sleep_ms(5);
        }
        sleep_ms(25);
    }

    void input_action(const std::string& action, const json& request) {
        if (action == "set_value" || action == "perform_secondary_action") {
            check_focus(observed);
            auto& element = selected_element(request, observed);
            if (action == "set_value") {
                if (!request.contains("value") || !request["value"].is_string() ||
                    request["value"].get_ref<const std::string&>().size() > 16384)
                    throw Error("invalid_argument", "value must be a string of at most 16 KiB.");
                set_element_value(element, request["value"].get<std::string>());
            } else {
                const auto secondary = required_string(request, "secondary_action", 80);
                perform_element_action(element, secondary, accessibility_state, observed);
            }
            return;
        }
        check_focus(observed);
        ReleaseGuard release_guard{*this};
        if (action == "press_key") {
            press_key(required_string(request, "key", 256));
            return;
        }
        if (action == "type_text") {
            type_text(required_string(request, "text", 16384));
            return;
        }
        Element* element = nullptr;
        if (request.contains("element_index")) {
            if (action != "click" || request.contains("x") || request.contains("y"))
                throw Error("invalid_argument", "Choose an element index or coordinates, not both.");
            element = &selected_element(request, observed);
        }
        const auto surface_index = element ? element->surface : selected_surface_index(request, observed);
        const auto& surface = observed.surfaces.at(surface_index);
        if (action == "click") {
            std::pair<int, int> point;
            if (element) point = {(element->rect.left + element->rect.right) / 2,
                                  (element->rect.top + element->rect.bottom) / 2};
            else point = coordinate(request, "x", "y", surface);
            validate_hit(point.first, point.second, surface);
            auto button_name = request.value("mouse_button", std::string("left"));
            unsigned int button = BTN_LEFT;
            if (button_name == "left" || button_name == "l") button = BTN_LEFT;
            else if (button_name == "middle" || button_name == "m") button = BTN_MIDDLE;
            else if (button_name == "right" || button_name == "r") button = BTN_RIGHT;
            else throw Error("invalid_button", "mouse_button must be left, right, or middle.");
            int count = 1;
            if (request.contains("click_count")) {
                if (!request["click_count"].is_number_integer())
                    throw Error("invalid_count", "click_count must be 1 or 2.");
                count = request["click_count"].get<int>();
            }
            if (count != 1 && count != 2) throw Error("invalid_count", "click_count must be 1 or 2.");
            bridge.mouse_move(point.first, point.second);
            sleep_ms(30);
            for (int i = 0; i < count; ++i) {
                send_button(button, true);
                sleep_ms(25);
                send_button(button, false);
                if (i + 1 < count) sleep_ms(50);
            }
            sleep_ms(80);
            return;
        }
        if (action == "scroll") {
            const auto point = coordinate(request, "x", "y", surface);
            validate_hit(point.first, point.second, surface);
            const double dx = number(request, "scrollX");
            const double dy = number(request, "scrollY");
            if (std::abs(dx) > 10000 || std::abs(dy) > 10000)
                throw Error("invalid_argument", "Scroll deltas must be between -10000 and 10000.");
            bridge.mouse_move(point.first, point.second);
            sleep_ms(20);
            // KWin's fake-input axis uses Wayland fixed-point scroll units. One
            // conventional wheel detent is 10.0 (Qt reports an angle delta of
            // 120 for it), matching the X11 wheel-button behavior.
            constexpr double axis_units_per_detent = 10.0;
            if (dy != 0) {
                const int detents = std::min(200, std::max(1, static_cast<int>(std::lround(std::abs(dy) / 50.0))));
                for (int i = 0; i < detents; ++i) {
                    throw_if_cancelled();
                    bridge.mouse_axis(0, dy > 0 ? axis_units_per_detent : -axis_units_per_detent);
                    sleep_ms(20);
                }
            }
            if (dx != 0) {
                const int detents = std::min(200, std::max(1, static_cast<int>(std::lround(std::abs(dx) / 50.0))));
                for (int i = 0; i < detents; ++i) {
                    throw_if_cancelled();
                    bridge.mouse_axis(1, dx > 0 ? axis_units_per_detent : -axis_units_per_detent);
                    sleep_ms(20);
                }
            }
            sleep_ms(50);
            return;
        }
        if (action == "drag") {
            const auto from = coordinate(request, "from_x", "from_y", surface);
            const auto to = coordinate(request, "to_x", "to_y", surface);
            validate_hit(from.first, from.second, surface);
            validate_hit(to.first, to.second, surface);
            bridge.mouse_move(from.first, from.second);
            sleep_ms(25);
            send_button(BTN_LEFT, true);
            sleep_ms(25);
            for (int step = 1; step <= 24; ++step) {
                const int x = from.first + (to.first - from.first) * step / 24;
                const int y = from.second + (to.second - from.second) * step / 24;
                throw_if_cancelled();
                bridge.mouse_move(x, y);
                sleep_ms(5);
            }
            send_button(BTN_LEFT, false);
            sleep_ms(60);
            return;
        }
        throw Error("unsupported_action", "Unknown Computer Use input action.");
    }

    json dispatch(const json& request) {
        if (!request.is_object())
            throw Error("invalid_argument", "Computer Use request must be a JSON object.");
        const auto action = required_string(request, "action", 80);
        if (action == "release") {
            observed = {};
            release_held();
            return {{"success", true}, {"output", "Observation released."}};
        }
        if (action == "list_windows") {
            json windows = json::array();
            for (const auto& window : bridge.list_windows()) windows.push_back(describe_json(window));
            return {{"success", true}, {"output", {{"windows", std::move(windows)}}}};
        }
        if (action == "list_apps") {
            return {{"success", true}, {"output", list_apps_from_windows(bridge.list_windows())}};
        }
        if (action == "get_window") {
            const auto window_id = parse_window_id(request);
            const auto window = require_window(window_id, true);
            if (request.contains("app")) {
                const auto expected = required_string(request, "app", 32768);
                if (expected != window.app && expected != window.executable)
                    throw Error("window_app_mismatch", "Window no longer belongs to the requested application.");
            }
            return {{"success", true}, {"output", {{"window", describe_json(window)}, {"requires_observation", true}}}};
        }
        if (action == "get_window_state") return observe(request);
        if (action == "launch_app") {
            observed = {};
            return {{"success", true}, {"output", launch_app_desktop(required_string(request, "app", 32768), false)}};
        }
        if (action == "activate_window") {
            const auto window_id = parse_window_id(request);
            const auto window = require_window(window_id, true);
            observed = {};
            bridge.activate(window);
            return {{"success", true}, {"output", {{"window", describe_json(window)}, {"requires_observation", true}}}};
        }
        static const std::set<std::string> actions{"click", "type_text", "press_key", "scroll",
            "drag", "set_value", "perform_secondary_action"};
        if (!actions.count(action)) throw Error("unsupported_action", "Unknown Computer Use action.");
        validate_observation(request);
        input_action(action, request);
        return {{"success", true}, {"output", {{"action", action},
            {"window", describe_json(observed.surfaces.front().window)},
            {"requires_observation", true}}}};
    }
};

KWinBackend::KWinBackend(X11State& accessibility_state) : impl_(std::make_unique<Impl>(accessibility_state)) {
    impl_->bridge.initialize();
}
KWinBackend::~KWinBackend() = default;
bool KWinBackend::available() const { return impl_->available(); }
void KWinBackend::tick() { if (impl_->available()) impl_->bridge.tick(); }
json KWinBackend::dispatch(const json& request) {
    try {
        return impl_->dispatch(request);
    } catch (const Error& error) {
        return {{"success", false}, {"error", error.code},
            {"output", {{"error", error.code}, {"message", error.what()}}}};
    } catch (const std::exception& error) {
        return {{"success", false}, {"error", "invalid_argument"},
            {"output", {{"error", "invalid_argument"}, {"message", error.what()}}}};
    }
}

json kwin_probe_availability() {
    json result{{"supported", true}, {"ready", false}, {"display_server", "wayland"},
        {"accessibility", "not_required"}, {"screen_recording", "not_required"},
        {"atspi", "unknown"}, {"session_type", "wayland"}, {"backend", "kwin_wayland"}};
    result["atspi"] = atspi_available() ? "available" : "unavailable";
    KWinBridge bridge;
    if (!bridge.initialize()) {
        result["supported"] = false;
        result["error"] = "COMPUTER_USE_DESKTOP_UNAVAILABLE";
        result["message"] = "KDE KWin Wayland protocols or ScreenShot2 D-Bus service are unavailable.";
        return result;
    }
    result["ready"] = true;
    return result;
}

} // namespace acecode::computer_use::linux_x11
#endif
