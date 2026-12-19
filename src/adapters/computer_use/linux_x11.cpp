#include "linux_native.hpp"

#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <set>
#include <thread>
#include <unistd.h>

namespace acecode::computer_use::linux_x11 {
namespace {
int ignore_x_error(Display*, XErrorEvent*) { return 0; }

struct Property {
    Atom type = 0;
    int format = 0;
    std::vector<unsigned long> words;
    std::string bytes;
    bool ok = false;
};

Property read_property(Display* display, Window window, Atom property, Atom requested_type = AnyPropertyType,
                       long max_units = 65536) {
    Property result;
    Atom actual = None;
    int format = 0;
    unsigned long count = 0, after = 0;
    unsigned char* data = nullptr;
    const auto status = XGetWindowProperty(display, window, property, 0, max_units, False, requested_type,
                                           &actual, &format, &count, &after, &data);
    if (status != Success || actual == None || !data) {
        if (data) XFree(data);
        return result;
    }
    result.ok = true;
    result.type = actual;
    result.format = format;
    if (format == 32) {
        result.words.reserve(count);
        const auto* values = reinterpret_cast<const unsigned long*>(data);
        for (unsigned long i = 0; i < count; ++i) result.words.push_back(values[i]);
    } else if (format == 8) {
        result.bytes.assign(reinterpret_cast<const char*>(data), count);
    }
    XFree(data);
    return result;
}

std::vector<Window> window_list_property(X11State& state, Atom property) {
    const auto value = read_property(state.display, state.root, property, XA_WINDOW);
    std::vector<Window> result;
    if (!value.ok || value.format != 32) return result;
    for (const auto word : value.words) {
        const auto window = static_cast<Window>(word);
        if (window != 0 && std::find(result.begin(), result.end(), window) == result.end())
            result.push_back(window);
    }
    return result;
}

std::vector<Atom> atom_list_property(X11State& state, Window window, Atom property) {
    const auto value = read_property(state.display, window, property, XA_ATOM);
    std::vector<Atom> result;
    if (!value.ok || value.format != 32) return result;
    for (const auto word : value.words) result.push_back(static_cast<Atom>(word));
    return result;
}

bool has_atom(const std::vector<Atom>& values, Atom wanted) {
    return wanted != 0 && std::find(values.begin(), values.end(), wanted) != values.end();
}

bool has_state(X11State& state, Window window, Atom wanted) {
    return has_atom(atom_list_property(state, window, state.atoms.net_wm_state), wanted);
}

std::string text_property(X11State& state, Window window, Atom property, Atom type) {
    const auto value = read_property(state.display, window, property, type, 4096);
    if (!value.ok || value.format != 8) return {};
    auto text = clean_utf8(value.bytes);
    const auto nul = text.find('\0');
    if (nul != std::string::npos) text.resize(nul);
    if (text.size() > 1024) text.resize(1024);
    return text;
}

std::string window_title(X11State& state, Window window) {
    auto title = text_property(state, window, state.atoms.net_wm_name, state.atoms.utf8_string);
    if (title.empty()) title = text_property(state, window, state.atoms.wm_name, XA_STRING);
    return title;
}

int window_pid(X11State& state, Window window) {
    const auto value = read_property(state.display, window, state.atoms.net_wm_pid, XA_CARDINAL, 1);
    if (!value.ok || value.format != 32 || value.words.empty()) return 0;
    return static_cast<int>(value.words.front());
}

bool window_attributes(X11State& state, Window window, XWindowAttributes& attributes) {
    attributes = {};
    if (!state.display || !window) return false;
    return XGetWindowAttributes(state.display, window, &attributes) != 0;
}

bool translate_to_root(X11State& state, Window window, Rect& rect) {
    XWindowAttributes attributes{};
    if (!window_attributes(state, window, attributes)) return false;
    int x = 0, y = 0;
    Window child = None;
    if (!XTranslateCoordinates(state.display, window, state.root, 0, 0, &x, &y, &child)) return false;
    rect = {x, y, x + attributes.width, y + attributes.height};
    return valid_rect(rect) && attributes.width <= 16384 && attributes.height <= 16384;
}

Window top_level_window(X11State& state, Window window) {
    if (!state.display || !window || window == state.root) return window;
    for (int depth = 0; depth < 64; ++depth) {
        Window root_return = None, parent = None;
        Window* children = nullptr;
        unsigned int count = 0;
        if (!XQueryTree(state.display, window, &root_return, &parent, &children, &count)) return window;
        if (children) XFree(children);
        if (parent == None || parent == state.root) return window;
        window = parent;
    }
    return window;
}

std::vector<Window> root_children(X11State& state) {
    std::vector<Window> result;
    if (!state.display) return result;
    Window root_return = None, parent = None;
    Window* children = nullptr;
    unsigned int count = 0;
    if (!XQueryTree(state.display, state.root, &root_return, &parent, &children, &count)) return result;
    if (children) {
        result.assign(children, children + count);
        XFree(children);
    }
    return result;
}

std::string fingerprint(const std::vector<WindowInfo>& windows, const std::vector<std::string>& relations) {
    std::string result;
    for (std::size_t i = 0; i < windows.size(); ++i) {
        if (i) result.push_back('|');
        result += std::to_string(static_cast<unsigned long>(windows[i].id)) + ":" +
            std::to_string(windows[i].pid) + ":" + std::to_string(windows[i].process_start) + ":" +
            std::to_string(windows[i].rect.left) + "," + std::to_string(windows[i].rect.top) + "," +
            std::to_string(windows[i].rect.right) + "," + std::to_string(windows[i].rect.bottom) + ":" +
            (i < relations.size() ? relations[i] : std::string{});
    }
    return result;
}

struct RelatedResult {
    std::vector<Surface> surfaces;
    std::string relationships;
};

RelatedResult collect_related(X11State& state, const WindowInfo& root) {
    RelatedResult result;
    std::vector<Surface> related;
    auto add_candidate = [&](const WindowInfo& info) {
        if (info.id == root.id || info.minimized) return;
        if (info.pid != root.pid || info.process_start != root.process_start) return;
        if (info.rect.right <= root.rect.left - 512 || info.rect.left >= root.rect.right + 512 ||
            info.rect.bottom <= root.rect.top - 512 || info.rect.top >= root.rect.bottom + 512) return;
        const auto types = atom_list_property(state, info.id, state.atoms.net_wm_window_type);
        const bool menu_type = has_atom(types, state.atoms.net_wm_window_type_popup_menu) ||
            has_atom(types, state.atoms.net_wm_window_type_menu);
        const bool combo_type = has_atom(types, state.atoms.net_wm_window_type_dropdown_menu) ||
            has_atom(types, state.atoms.net_wm_window_type_combo);
        std::string relation;
        Window current = info.id;
        for (int depth = 0; depth < 8; ++depth) {
            const auto transient = read_property(state.display, current, state.atoms.wm_transient_for, XA_WINDOW, 1);
            if (!transient.ok || transient.format != 32 || transient.words.empty()) break;
            Window parent = static_cast<Window>(transient.words.front());
            if (parent == root.id) { relation = "owned_window"; break; }
            if (parent == 0 || parent == current) break;
            current = parent;
        }
        if (relation.empty() && info.override_redirect) {
            if (combo_type) relation = "combo_list";
            else if (menu_type) relation = "menu";
        }
        if (relation.empty()) return;
        Surface surface;
        surface.window = info;
        surface.relation = relation;
        related.push_back(std::move(surface));
    };
    for (auto& info : list_managed_windows(state)) add_candidate(info);
    const auto stacking = root_children(state);
    if (stacking.size() <= 1024) {
        for (const auto window : stacking) {
            if (window == state.overlay_window || window == root.id) continue;
            XWindowAttributes attributes{};
            if (!window_attributes(state, window, attributes)) continue;
            if (!attributes.override_redirect || attributes.map_state != IsViewable ||
                attributes.c_class == InputOnly || has_state(state, window, state.atoms.net_wm_state_hidden))
                continue;
            WindowInfo info;
            info.id = window;
            info.pid = window_pid(state, window);
            if (info.pid <= 0) continue;
            info.executable = process_executable(static_cast<pid_t>(info.pid));
            if (info.executable.empty()) continue;
            info.app = info.executable;
            info.process_start = process_start(static_cast<pid_t>(info.pid));
            if (!info.process_start) continue;
            info.title = window_title(state, window);
            if (!translate_to_root(state, window, info.rect)) continue;
            info.override_redirect = true;
            add_candidate(info);
        }
    }
    // Keep stable order by top-level stacking position when available.
    std::vector<std::pair<std::size_t, Surface>> ordered;
    std::vector<Window> all_roots = stacking;
    for (std::size_t i = 0; i < related.size(); ++i) {
        const auto frame = top_level_window(state, related[i].window.id);
        auto found = std::find(all_roots.begin(), all_roots.end(), frame);
        const std::size_t position = found == all_roots.end() ? 0 : static_cast<std::size_t>(found - all_roots.begin());
        ordered.push_back({position, std::move(related[i])});
    }
    std::stable_sort(ordered.begin(), ordered.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<WindowInfo> ordered_windows;
    std::vector<std::string> ordered_relations;
    for (auto& item : ordered) {
        ordered_windows.push_back(item.second.window);
        ordered_relations.push_back(item.second.relation);
        result.surfaces.push_back(std::move(item.second));
    }
    result.relationships = fingerprint(ordered_windows, ordered_relations);
    return result;
}

std::optional<WindowInfo> inspect_window(X11State& state, Window id) {
    if (!state.display || !id) return std::nullopt;
    XWindowAttributes attributes{};
    if (!window_attributes(state, id, attributes)) return std::nullopt;
    const bool hidden = has_state(state, id, state.atoms.net_wm_state_hidden);
    if ((attributes.map_state != IsViewable && !hidden) || attributes.c_class == InputOnly) return std::nullopt;
    WindowInfo info;
    info.id = id;
    info.pid = window_pid(state, id);
    if (info.pid <= 0 || info.pid == static_cast<int>(getpid())) return std::nullopt;
    info.executable = process_executable(static_cast<pid_t>(info.pid));
    info.app = info.executable.empty() ? "unknown" : info.executable;
    info.process_start = process_start(static_cast<pid_t>(info.pid));
    if (!info.process_start) return std::nullopt;
    info.title = window_title(state, id);
    if (!translate_to_root(state, id, info.rect)) return std::nullopt;
    info.minimized = hidden;
    info.override_redirect = attributes.override_redirect;
    return info;
}

std::vector<WindowInfo> collect_windows(X11State& state, bool include_override) {
    std::vector<WindowInfo> result;
    std::set<Window> seen;
    std::vector<Window> listed = window_list_property(state, state.atoms.net_client_list_stacking);
    if (listed.empty()) listed = window_list_property(state, state.atoms.net_client_list);
    if (listed.empty()) {
        // WM-less or incomplete EWMH servers: fall back to mapped root children.
        for (const auto window : root_children(state)) {
            XWindowAttributes attrs{};
            if (!window_attributes(state, window, attrs)) continue;
            if (!attrs.override_redirect && attrs.map_state == IsViewable && attrs.c_class != InputOnly)
                listed.push_back(window);
        }
    }
    auto add = [&](Window window, bool override_required) {
        if (!window || window == state.overlay_window || seen.count(window)) return;
        XWindowAttributes attributes{};
        if (!window_attributes(state, window, attributes)) return;
        const bool hidden = has_state(state, window, state.atoms.net_wm_state_hidden);
        if ((attributes.map_state != IsViewable && !hidden) || attributes.c_class == InputOnly) return;
        if (!override_required && attributes.override_redirect) return;
        if (override_required && (!attributes.override_redirect || hidden)) return;
        const auto types = atom_list_property(state, window, state.atoms.net_wm_window_type);
        if (has_atom(types, state.atoms.net_wm_window_type_desktop) ||
            has_atom(types, state.atoms.net_wm_window_type_dock) ||
            has_atom(types, state.atoms.net_wm_window_type_tooltip)) return;
        auto info = inspect_window(state, window);
        if (!info) return;
        seen.insert(window);
        result.push_back(std::move(*info));
    };
    if (include_override) {
        // Managed entries first preserve EWMH stacking order; override-redirect
        // windows are collected below for related-surface matching.
        for (const auto window : listed) add(window, false);
    } else {
        for (const auto window : listed) add(window, false);
    }
    if (include_override) {
        const auto children = root_children(state);
        if (children.size() <= 1024)
            for (const auto window : children) add(window, true);
    }
    return result;
}

std::optional<WindowInfo> find_any_window(X11State& state, Window id) {
    for (auto& info : collect_windows(state, true))
        if (info.id == id) return info;
    return std::nullopt;
}

bool window_is_allowed_target(X11State& state, Window top, const Surface& surface) {
    const auto target_frame = top_level_window(state, surface.window.id);
    return top == target_frame;
}

std::optional<Rect> root_child_rect(X11State& state, Window child) {
    XWindowAttributes attributes{};
    if (!window_attributes(state, child, attributes)) return std::nullopt;
    if (attributes.map_state != IsViewable || attributes.c_class == InputOnly) return std::nullopt;
    const int x = attributes.x, y = attributes.y;
    return Rect{x, y, x + attributes.width, y + attributes.height};
}
} // namespace

X11State::X11State() {
    display = XOpenDisplay(nullptr);
    if (!display) {
        const char* wayland = std::getenv("WAYLAND_DISPLAY");
        const char* x11 = std::getenv("DISPLAY");
        if (wayland && *wayland && (!x11 || !*x11)) {
            error_code = "COMPUTER_USE_WAYLAND_UNSUPPORTED";
            error_message = "Native Wayland does not expose global window capture or input. Use an X11 session or XWayland applications.";
        } else {
            error_code = "COMPUTER_USE_DESKTOP_UNAVAILABLE";
            error_message = "No reachable X11 display. Start an X11 or XWayland session and try again.";
        }
        return;
    }
    XSetErrorHandler(ignore_x_error);
    screen = DefaultScreen(display);
    root = RootWindow(display, screen);
    atoms.net_client_list = atom("_NET_CLIENT_LIST");
    atoms.net_client_list_stacking = atom("_NET_CLIENT_LIST_STACKING");
    atoms.net_wm_pid = atom("_NET_WM_PID");
    atoms.net_wm_name = atom("_NET_WM_NAME");
    atoms.utf8_string = atom("UTF8_STRING");
    atoms.wm_name = atom("WM_NAME");
    atoms.wm_class = atom("WM_CLASS");
    atoms.net_wm_window_type = atom("_NET_WM_WINDOW_TYPE");
    atoms.net_wm_window_type_normal = atom("_NET_WM_WINDOW_TYPE_NORMAL");
    atoms.net_wm_window_type_dialog = atom("_NET_WM_WINDOW_TYPE_DIALOG");
    atoms.net_wm_window_type_utility = atom("_NET_WM_WINDOW_TYPE_UTILITY");
    atoms.net_wm_window_type_menu = atom("_NET_WM_WINDOW_TYPE_MENU");
    atoms.net_wm_window_type_dropdown_menu = atom("_NET_WM_WINDOW_TYPE_DROPDOWN_MENU");
    atoms.net_wm_window_type_popup_menu = atom("_NET_WM_WINDOW_TYPE_POPUP_MENU");
    atoms.net_wm_window_type_combo = atom("_NET_WM_WINDOW_TYPE_COMBO");
    atoms.net_wm_window_type_desktop = atom("_NET_WM_WINDOW_TYPE_DESKTOP");
    atoms.net_wm_window_type_dock = atom("_NET_WM_WINDOW_TYPE_DOCK");
    atoms.net_wm_window_type_tooltip = atom("_NET_WM_WINDOW_TYPE_TOOLTIP");
    atoms.net_wm_state = atom("_NET_WM_STATE");
    atoms.net_wm_state_hidden = atom("_NET_WM_STATE_HIDDEN");
    atoms.net_wm_state_skip_taskbar = atom("_NET_WM_STATE_SKIP_TASKBAR");
    atoms.net_active_window = atom("_NET_ACTIVE_WINDOW");
    atoms.wm_transient_for = atom("WM_TRANSIENT_FOR");
    atoms.wm_state = atom("WM_STATE");
    atoms.wm_protocols = atom("WM_PROTOCOLS");
    int event = 0, error = 0, major = 0, minor = 0;
    has_xtest = XTestQueryExtension(display, &event, &error, &major, &minor) != 0;
    has_composite = XCompositeQueryExtension(display, &event, &error) != 0;
    has_xfixes = XFixesQueryExtension(display, &event, &error) != 0;
    has_xshape = XShapeQueryExtension(display, &event, &error) != 0;
    has_xrandr = XRRQueryExtension(display, &event, &error) != 0;
    int opcode = 0;
    has_xkb = XkbQueryExtension(display, &opcode, &event, &error, &major, &minor) != 0;
}

X11State::~X11State() {
    if (overlay_window) overlay_window = 0;
    if (display) {
        XCloseDisplay(display);
        display = nullptr;
    }
}

void X11State::ensure_ok() const {
    if (!display) throw Error(error_code.empty() ? "COMPUTER_USE_DESKTOP_UNAVAILABLE" : error_code,
        error_message.empty() ? "No reachable X11 display." : error_message);
}

Atom X11State::atom(const char* name) const {
    return display ? XInternAtom(display, name, False) : None;
}

std::vector<WindowInfo> list_managed_windows(X11State& state) {
    state.ensure_ok();
    return collect_windows(state, false);
}

WindowInfo requested_window_info(X11State& state, Window id, bool allow_minimized) {
    state.ensure_ok();
    if (!id) throw Error("invalid_window", "Use a window id returned by computer_list_windows.");
    if (const auto found = find_any_window(state, id)) {
        if (!allow_minimized && found->minimized)
            throw Error("window_minimized", "Activate the minimized window before observing it.");
        return *found;
    }
    XWindowAttributes attributes{};
    if (!window_attributes(state, id, attributes))
        throw Error("window_unavailable", "Window is closed or unavailable. List windows and observe again.");
    if (has_state(state, id, state.atoms.net_wm_state_hidden) || attributes.map_state != IsViewable)
        throw Error("window_minimized", "Activate the minimized window before observing it.");
    throw Error("window_unavailable", "The selected window is not a manageable application window. List windows and try again.");
}

json describe_json(const WindowInfo& window) {
    return {{"id", static_cast<unsigned long>(window.id)}, {"pid", window.pid},
        {"app", window.app}, {"executable_path", window.executable}, {"title", window.title},
        {"minimized", window.minimized},
        {"bounds", {{"x", window.rect.left}, {"y", window.rect.top},
                    {"width", rect_width(window.rect)}, {"height", rect_height(window.rect)}}},
        {"coordinate_space", "screen_pixels"}};
}

std::vector<Surface> related_surfaces(X11State& state, const WindowInfo& root) {
    const auto related = collect_related(state, root);
    std::vector<Surface> result;
    result.push_back(Surface{root, "main", {}, 0, 0});
    const auto& all = related.surfaces;
    if (all.size() <= 3) {
        for (const auto& surface : all) result.push_back(surface);
    } else {
        for (std::size_t i = all.size() - 3; i < all.size(); ++i) result.push_back(all[i]);
    }
    return result;
}

std::string relationship_fingerprint(X11State& state, const WindowInfo& root, std::size_t* total_surfaces) {
    const auto related = collect_related(state, root);
    if (total_surfaces) *total_surfaces = related.surfaces.size() + 1;
    return related.relationships;
}

void validate_surfaces(X11State& state, const Observation& observation) {
    state.ensure_ok();
    if (observation.surfaces.empty()) throw Error("stale_observation", "Observation has no surfaces. Observe again.");
    for (const auto& surface : observation.surfaces) {
        const auto current = inspect_window(state, surface.window.id);
        if (!current || current->pid != surface.window.pid ||
            current->process_start != surface.window.process_start ||
            current->executable != surface.window.executable ||
            !same_rect(current->rect, surface.window.rect) ||
            has_state(state, surface.window.id, state.atoms.net_wm_state_hidden))
            throw Error("stale_surface", "An observed window or popup moved, closed, or changed identity. Observe again.");
    }
    const auto current_info = inspect_window(state, observation.surfaces.front().window.id);
    if (!current_info) throw Error("stale_window", "The observed window is no longer available. Observe again.");
    const auto related = collect_related(state, *current_info);
    if (related.relationships != observation.relationships)
        throw Error("stale_surface", "A related window, menu, or dropdown changed. Observe the complete window state again.");
    const auto current_surfaces = related_surfaces(state, *current_info);
    if (current_surfaces.size() != observation.surfaces.size())
        throw Error("stale_surface", "Related windows changed. Observe again.");
    for (std::size_t i = 0; i < current_surfaces.size(); ++i)
        if (current_surfaces[i].window.id != observation.surfaces[i].window.id ||
            current_surfaces[i].relation != observation.surfaces[i].relation ||
            !same_rect(current_surfaces[i].window.rect, observation.surfaces[i].window.rect))
            throw Error("stale_surface", "Related windows were replaced or moved. Observe again.");
}

Window active_window(X11State& state) {
    if (!state.display) return 0;
    const auto value = read_property(state.display, state.root, state.atoms.net_active_window, XA_WINDOW, 1);
    if (!value.ok || value.format != 32 || value.words.empty()) return 0;
    return static_cast<Window>(value.words.front());
}

Window input_focus(X11State& state) {
    if (!state.display) return 0;
    Window focus = None;
    int revert = 0;
    XGetInputFocus(state.display, &focus, &revert);
    if (focus == None || focus == PointerRoot || focus == state.root) return 0;
    return focus;
}

bool belongs_to_group(X11State& state, Window window, const Observation& observation) {
    if (!window || !state.display) return false;
    for (const auto& surface : observation.surfaces) {
        if (window == surface.window.id) return true;
        if (top_level_window(state, window) == top_level_window(state, surface.window.id)) return true;
    }
    return false;
}

void check_focus(X11State& state, const Observation& observation, bool keyboard) {
    state.ensure_ok();
    const auto active = active_window(state);
    if (!belongs_to_group(state, active, observation))
        throw Error("focus_changed", "The observed window group is not the active window. Activate and observe again.");
    if (keyboard) {
        const auto focus = input_focus(state);
        if (!focus || !belongs_to_group(state, focus, observation) || observation.focus == 0 ||
            focus != observation.focus)
            throw Error("focus_changed", "Keyboard focus changed or is not observable. Activate the target and observe again.");
    }
}

void activate_window(X11State& state, const WindowInfo& window) {
    state.ensure_ok();
    if (!same_window_identity(state, window))
        throw Error("stale_window", "The selected window was replaced or closed.");
    const auto request_activation = [&]() {
        XEvent event{};
        event.xclient.type = ClientMessage;
        event.xclient.window = window.id;
        event.xclient.message_type = state.atoms.net_active_window;
        event.xclient.format = 32;
        event.xclient.data.l[0] = 2;  // pager/user activation source
        event.xclient.data.l[1] = CurrentTime;
        event.xclient.data.l[2] = 0;
        XSendEvent(state.display, state.root, False, SubstructureRedirectMask | SubstructureNotifyMask, &event);
        XRaiseWindow(state.display, window.id);
        XFlush(state.display);
    };
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    auto next_request = Clock::now();
    do {
        if (Clock::now() >= next_request) {
            request_activation();
            next_request = Clock::now() + std::chrono::milliseconds(180);
        }
        if (active_window(state) == window.id && same_window_identity(state, window)) {
            const auto current_focus = input_focus(state);
            if (!current_focus ||
                top_level_window(state, current_focus) != top_level_window(state, window.id)) {
                XSetInputFocus(state.display, window.id, RevertToPointerRoot, CurrentTime);
                XSync(state.display, False);
            }
            if (active_window(state) == window.id && same_window_identity(state, window)) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } while (Clock::now() < deadline);
    throw Error("activation_failed", "The window manager did not focus the requested window. Activate it manually and observe again.");
}

void validate_hit(X11State& state, int x, int y, const Surface& surface, const Observation&) {
    state.ensure_ok();
    if (x < surface.window.rect.left || x >= surface.window.rect.right ||
        y < surface.window.rect.top || y >= surface.window.rect.bottom)
        throw Error("invalid_coordinate", "Target is outside the selected surface.");
    const auto children = root_children(state);
    Window topmost = None;
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
        const Window child = *it;
        if (child == state.overlay_window) continue;
        const auto rect = root_child_rect(state, child);
        if (!rect) continue;
        if (x >= rect->left && x < rect->right && y >= rect->top && y < rect->bottom) {
            topmost = child;
            break;
        }
    }
    if (!topmost) throw Error("target_unavailable", "Input target is not on the visible desktop.");
    if (!window_is_allowed_target(state, topmost, surface))
        throw Error("target_obscured", "Another window covers this input point. Observe the active window or dialog before acting.");
}

bool unobstructed_visible(X11State& state, Window window, const Rect& rect) {
    if (!state.display || !valid_rect(rect)) return false;
    XWindowAttributes root_attributes{};
    if (!window_attributes(state, state.root, root_attributes)) return false;
    if (rect.left < 0 || rect.top < 0 || rect.right > root_attributes.width || rect.bottom > root_attributes.height)
        return false;
    const auto target = top_level_window(state, window);
    const auto children = root_children(state);
    auto target_it = std::find(children.rbegin(), children.rend(), target);
    if (target_it == children.rend()) return false;
    for (auto it = children.rbegin(); it != target_it; ++it) {
        const Window child = *it;
        if (child == state.overlay_window) continue;
        const auto child_rect = root_child_rect(state, child);
        if (!child_rect) continue;
        if (child_rect->right <= rect.left || child_rect->left >= rect.right ||
            child_rect->bottom <= rect.top || child_rect->top >= rect.bottom) continue;
        return false;
    }
    return true;
}

Rect window_rect(X11State& state, Window id) {
    Rect rect;
    if (!translate_to_root(state, id, rect)) throw Error("stale_window", "Window geometry is unavailable. Observe again.");
    return rect;
}

bool same_window_identity(X11State& state, const WindowInfo& window) {
    const auto current = inspect_window(state, window.id);
    return current && current->pid == window.pid && current->process_start == window.process_start &&
        current->executable == window.executable && same_rect(current->rect, window.rect);
}
} // namespace acecode::computer_use::linux_x11
