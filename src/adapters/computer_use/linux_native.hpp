#pragma once

#ifdef __linux__
#include <X11/Xlib.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace acecode::computer_use::linux_x11 {
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

struct Error : std::runtime_error {
    std::string code;
    Error(std::string code, const std::string& message) : std::runtime_error(message), code(std::move(code)) {}
};

struct Rect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
};

inline std::string clean_utf8(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    std::size_t i = 0;
    while (i < value.size()) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        std::size_t length = 0;
        if (c < 0x80) length = 1;
        else if ((c & 0xe0) == 0xc0) length = 2;
        else if ((c & 0xf0) == 0xe0) length = 3;
        else if ((c & 0xf8) == 0xf0) length = 4;
        if (!length || i + length > value.size()) { out.push_back('?'); ++i; continue; }
        bool valid = true;
        for (std::size_t j = 1; j < length; ++j)
            if ((static_cast<unsigned char>(value[i + j]) & 0xc0) != 0x80) { valid = false; break; }
        if (!valid) { out.push_back('?'); ++i; continue; }
        out.append(value, i, length);
        i += length;
    }
    return out;
}

inline bool valid_rect(const Rect& rect) {
    return rect.right > rect.left && rect.bottom > rect.top;
}
inline bool same_rect(const Rect& a, const Rect& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
inline int rect_width(const Rect& rect) { return rect.right - rect.left; }
inline int rect_height(const Rect& rect) { return rect.bottom - rect.top; }

struct WindowInfo {
    Window id = 0;
    pid_t pid = 0;
    std::uint64_t process_start = 0;
    std::string app;
    std::string executable;
    std::string title;
    std::string uuid;
    Rect rect{};
    Rect client_rect{};
    bool minimized = false;
    bool override_redirect = false;
};

struct Surface {
    WindowInfo window;
    std::string relation = "main";
    std::string screenshot_id;
    int width = 0;
    int height = 0;
};

struct ElementAx;
struct Element {
    std::shared_ptr<ElementAx> ax;
    Rect rect{};
    Rect ax_rect{};
    std::size_t surface = 0;
    bool secure = false;
    json actions = json::array();
    std::string role;
};

struct Observation {
    std::string id;
    Clock::time_point time{};
    std::vector<Surface> surfaces;
    std::vector<Element> elements;
    Window foreground = 0;
    pid_t foreground_pid = 0;
    Window focus = 0;
    Rect focus_rect{};
    bool has_focus_rect = false;
    std::string relationships;
};

struct PointerSprite {
    bool visible = false;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int hotspot_x = 0;
    int hotspot_y = 0;
    bool pressed = false;
    std::vector<unsigned char> rgba;  // premultiplied RGBA, tightly packed
};

struct X11Atoms {
    Atom net_client_list = 0;
    Atom net_client_list_stacking = 0;
    Atom net_wm_pid = 0;
    Atom net_wm_name = 0;
    Atom utf8_string = 0;
    Atom wm_name = 0;
    Atom wm_class = 0;
    Atom net_wm_window_type = 0;
    Atom net_wm_window_type_normal = 0;
    Atom net_wm_window_type_dialog = 0;
    Atom net_wm_window_type_utility = 0;
    Atom net_wm_window_type_menu = 0;
    Atom net_wm_window_type_dropdown_menu = 0;
    Atom net_wm_window_type_popup_menu = 0;
    Atom net_wm_window_type_combo = 0;
    Atom net_wm_window_type_desktop = 0;
    Atom net_wm_window_type_dock = 0;
    Atom net_wm_window_type_tooltip = 0;
    Atom net_wm_state = 0;
    Atom net_wm_state_hidden = 0;
    Atom net_wm_state_skip_taskbar = 0;
    Atom net_active_window = 0;
    Atom wm_transient_for = 0;
    Atom wm_state = 0;
    Atom wm_protocols = 0;
};

struct X11State {
    Display* display = nullptr;
    int screen = 0;
    Window root = 0;
    Window overlay_window = 0;
    X11Atoms atoms;
    bool has_xtest = false;
    bool has_composite = false;
    bool has_xfixes = false;
    bool has_xshape = false;
    bool has_xrandr = false;
    bool has_xkb = false;
    std::string error_code;
    std::string error_message;

    X11State();
    ~X11State();
    X11State(const X11State&) = delete;
    X11State& operator=(const X11State&) = delete;

    bool ok() const { return display != nullptr; }
    void ensure_ok() const;
    Atom atom(const char* name) const;
};

class PointerOverlay {
public:
    explicit PointerOverlay(X11State& state);
    ~PointerOverlay();
    PointerOverlay(const PointerOverlay&) = delete;
    PointerOverlay& operator=(const PointerOverlay&) = delete;

    void configure(const std::string& style, const std::string& color);
    void show(int x, int y, bool pressed = false);
    void hide();
    void suppress(bool suppressed);
    void settle();
    void tick();
    PointerSprite snapshot() const;
    bool owns_window(Window window) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// X11 windows, focus, surfaces and input-target validation.
std::vector<WindowInfo> list_managed_windows(X11State& state);
WindowInfo requested_window_info(X11State& state, Window id, bool allow_minimized = false);
json describe_json(const WindowInfo& window);
std::vector<Surface> related_surfaces(X11State& state, const WindowInfo& root);
std::string relationship_fingerprint(X11State& state, const WindowInfo& root, std::size_t* total_surfaces = nullptr);
void validate_surfaces(X11State& state, const Observation& observation);
Window active_window(X11State& state);
Window input_focus(X11State& state);
bool belongs_to_group(Window window, const Observation& observation);
void check_focus(X11State& state, const Observation& observation, bool keyboard);
void activate_window(X11State& state, const WindowInfo& window);
void validate_hit(X11State& state, int x, int y, const Surface& surface, const Observation& observation);
bool unobstructed_visible(X11State& state, Window window, const Rect& rect);
Rect window_rect(X11State& state, Window id);
bool same_window_identity(X11State& state, const WindowInfo& window);

// Applications and process identity.
std::string process_executable(pid_t pid);
std::uint64_t process_start(pid_t pid);
json list_apps(X11State& state);
json list_apps_from_windows(const std::vector<WindowInfo>& windows);
json launch_app(X11State& state, const std::string& application);
json launch_app_desktop(const std::string& application, bool force_x11);

// Capture and pointer composition.
std::pair<int, int> image_size(int width, int height);
void composite_pointer_rgba(std::vector<unsigned char>& rgba, int width, int height,
                            int pointer_x, int pointer_y, const PointerSprite& sprite);
json geometry_json(const Surface& surface);
json element_bounds_json(const Rect& rect, const Surface& surface);
struct CapturedSurface {
    json descriptor;
    json attachment;
};
CapturedSurface capture_surface(X11State& state, PointerOverlay& overlay, Surface& surface,
                                const std::string& observation_id, std::size_t index);
CapturedSurface encode_capture_rgba(Surface& surface, int native_width, int native_height,
                                    std::vector<unsigned char> rgba, const std::string& method,
                                    const json& cursor, const std::string& observation_id,
                                    std::size_t index, const std::string& fallback_reason = {});

// Input and revocation.
void input_action(const std::string& action, const json& request, X11State& state,
                  Observation& observation, PointerOverlay& overlay);
void revoke_input(X11State& state);

// request_cancel() is async-signal-safe. Long input sequences poll it so held
// keys, the keyboard map and the input method are restored before the helper exits.
void request_cancel() noexcept;
void throw_if_cancelled();
// The broker kills the helper after 20 s and loses the observation, so typing
// stops earlier and reports how much of the text was delivered.
constexpr auto kTypingBudget = std::chrono::seconds(14);
void check_typing_budget(Clock::time_point deadline, std::size_t typed, std::size_t total);

// Accessibility.
bool atspi_available();
json accessibility_for_surface(X11State& state, const Surface& surface, std::size_t surface_index,
                               Observation& observation, Clock::time_point deadline);
void verify_element(Element& element, const json& request, const Observation& observation);
void set_element_value(Element& element, const std::string& value);
void perform_element_action(Element& element, const std::string& secondary, X11State& state,
                            const Observation& observation);

// Availability probe returned by `acecode-computer-use --availability`.
json probe_availability();
} // namespace acecode::computer_use::linux_x11
#endif
