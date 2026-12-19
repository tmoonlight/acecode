#include "linux_native.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef ACECODE_HAS_ATSPI
#include <atspi/atspi.h>
#endif

namespace acecode::computer_use::linux_x11 {
#ifdef ACECODE_HAS_ATSPI
namespace {
template<class T> struct GObjectDeleter {
    void operator()(T* value) const noexcept {
        if (value) g_object_unref(G_OBJECT(value));
    }
};
template<class T> using GObjectRef = std::unique_ptr<T, GObjectDeleter<T>>;

std::string take_string(gchar* value, std::size_t limit = 4096) {
    if (!value) return {};
    std::string result = clean_utf8(std::string(value));
    g_free(value);
    if (result.size() > limit) result.resize(limit);
    return result;
}

struct ErrorScope {
    GError* error = nullptr;
    ~ErrorScope() { if (error) g_error_free(error); }
    void clear() { if (error) { g_error_free(error); error = nullptr; } }
};

GObjectRef<AtspiStateSet> states(AtspiAccessible* accessible) {
    return GObjectRef<AtspiStateSet>(atspi_accessible_get_state_set(accessible));
}

bool has_state(AtspiAccessible* accessible, AtspiStateType state) {
    auto set = states(accessible);
    return set && atspi_state_set_contains(set.get(), state);
}

std::optional<Rect> accessible_rect(AtspiAccessible* accessible) {
    if (!accessible) return std::nullopt;
    GObjectRef<AtspiComponent> component(atspi_accessible_get_component_iface(accessible));
    if (!component) return std::nullopt;
    ErrorScope error;
    AtspiRect* rect = atspi_component_get_extents(component.get(), ATSPI_COORD_TYPE_SCREEN, &error.error);
    if (!rect) return std::nullopt;
    const Rect result{rect->x, rect->y, rect->x + rect->width, rect->y + rect->height};
    g_boxed_free(ATSPI_TYPE_RECT, rect);
    return valid_rect(result) ? std::optional<Rect>(result) : std::nullopt;
}

std::string accessible_role_name(AtspiAccessible* accessible, AtspiRole role) {
    ErrorScope error;
    auto name = take_string(atspi_accessible_get_role_name(accessible, &error.error), 80);
    if (!name.empty()) return name;
    (void)role;
    return "unknown";
}

std::string accessible_name(AtspiAccessible* accessible, std::size_t limit) {
    ErrorScope error;
    return take_string(atspi_accessible_get_name(accessible, &error.error), limit);
}

std::string accessible_text_value(AtspiAccessible* accessible) {
    GObjectRef<AtspiText> text(atspi_accessible_get_text_iface(accessible));
    if (!text) return {};
    ErrorScope error;
    const auto count = atspi_text_get_character_count(text.get(), &error.error);
    if (count < 0) return {};
    error.clear();
    auto value = take_string(atspi_text_get_text(text.get(), 0, std::min(count, 2048), &error.error), 2048);
    return value;
}

struct ActionInfo {
    std::vector<std::string> names;
    GObjectRef<AtspiAction> action;
};

ActionInfo read_actions(AtspiAccessible* accessible) {
    ActionInfo info;
    info.action.reset(atspi_accessible_get_action_iface(accessible));
    if (!info.action) return info;
    ErrorScope error;
    const auto count = atspi_action_get_n_actions(info.action.get(), &error.error);
    if (count <= 0) { info.action.reset(); return info; }
    for (int i = 0; i < std::min(count, 16); ++i) {
        auto name = take_string(atspi_action_get_action_name(info.action.get(), i, &error.error), 64);
        std::transform(name.begin(), name.end(), name.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        info.names.push_back(std::move(name));
    }
    return info;
}

bool role_is_toggle(AtspiRole role) {
    return role == ATSPI_ROLE_CHECK_BOX || role == ATSPI_ROLE_RADIO_BUTTON ||
        role == ATSPI_ROLE_TOGGLE_BUTTON || role == ATSPI_ROLE_CHECK_MENU_ITEM ||
        role == ATSPI_ROLE_RADIO_MENU_ITEM
#if ATSPI_MAJOR_VERSION > 2 || (ATSPI_MAJOR_VERSION == 2 && ATSPI_MINOR_VERSION >= 55)
        || role == ATSPI_ROLE_SWITCH
#endif
        ;
}

bool role_is_selectable(AtspiRole role) {
    return role == ATSPI_ROLE_LIST_ITEM || role == ATSPI_ROLE_MENU_ITEM ||
        role == ATSPI_ROLE_TABLE_CELL || role == ATSPI_ROLE_TREE_ITEM ||
        role == ATSPI_ROLE_CHECK_BOX || role == ATSPI_ROLE_RADIO_BUTTON;
}

bool role_is_window(AtspiRole role) {
    return role == ATSPI_ROLE_FRAME || role == ATSPI_ROLE_WINDOW || role == ATSPI_ROLE_DIALOG ||
        role == ATSPI_ROLE_ALERT;
}

AtspiAccessible* find_application(pid_t pid) {
    const auto desktop_count = atspi_get_desktop_count();
    if (desktop_count <= 0) return nullptr;
    GObjectRef<AtspiAccessible> desktop(atspi_get_desktop(0));
    if (!desktop) return nullptr;
    ErrorScope error;
    const auto count = atspi_accessible_get_child_count(desktop.get(), &error.error);
    if (count <= 0) return nullptr;
    for (int i = 0; i < std::min(count, 256); ++i) {
        ErrorScope child_error;
        auto* child = atspi_accessible_get_child_at_index(desktop.get(), i, &child_error.error);
        if (!child) continue;
        ErrorScope pid_error;
        const auto child_pid = atspi_accessible_get_process_id(child, &pid_error.error);
        if (!pid_error.error && static_cast<pid_t>(child_pid) == pid) return child;
        g_object_unref(child);
    }
    return nullptr;
}

struct SurfaceRootMatch {
    AtspiAccessible* accessible = nullptr;
    bool local_coordinates = false;
};

bool rects_intersect(const Rect& a, const Rect& b) {
    return valid_rect(a) && valid_rect(b) && a.right > b.left && a.left < b.right &&
        a.bottom > b.top && a.top < b.bottom;
}

std::int64_t rect_distance(const Rect& a, const Rect& b) {
    return std::abs(static_cast<std::int64_t>(a.left) - b.left) +
        std::abs(static_cast<std::int64_t>(a.top) - b.top) +
        std::abs(static_cast<std::int64_t>(a.right) - b.right) +
        std::abs(static_cast<std::int64_t>(a.bottom) - b.bottom);
}

SurfaceRootMatch find_surface_root(AtspiAccessible* application, const Surface& surface) {
    SurfaceRootMatch result;
    if (!application) return result;
    const Rect frame = surface.window.rect;
    const bool has_client = valid_rect(surface.window.client_rect);
    const Rect client = has_client ? surface.window.client_rect : frame;
    ErrorScope error;
    const auto count = atspi_accessible_get_child_count(application, &error.error);
    if (count <= 0) return result;
    AtspiAccessible* best = nullptr;
    std::int64_t best_score = -1;
    bool best_local = false;
    for (int i = 0; i < std::min(count, 512); ++i) {
        ErrorScope child_error;
        auto* child = atspi_accessible_get_child_at_index(application, i, &child_error.error);
        if (!child) continue;
        const auto raw_opt = accessible_rect(child);
        if (!raw_opt) {
            g_object_unref(child);
            continue;
        }
        const Rect raw = *raw_opt;
        const int width = rect_width(raw);
        const int height = rect_height(raw);
        const bool raw_at_origin = std::abs(raw.left) <= 1 && std::abs(raw.top) <= 1;
        const bool client_size = has_client &&
            std::abs(width - rect_width(client)) <= 2 && std::abs(height - rect_height(client)) <= 2;
        const bool frame_match = raw.left == frame.left && raw.top == frame.top &&
            std::abs(width - rect_width(frame)) <= 2 && std::abs(height - rect_height(frame)) <= 2;
        std::int64_t child_score = -1;
        bool child_local = false;
        // Native Wayland apps cannot know their global screen origin, so AT-SPI
        // reports client-local rectangles starting at (0,0). XWayland apps report
        // global rectangles (or the global frame rectangle at the root).
        if (has_client && raw_at_origin && client_size && !frame_match) {
            const Rect translated{raw.left + client.left, raw.top + client.top,
                raw.right + client.left, raw.bottom + client.top};
            if (rects_intersect(translated, frame)) {
                child_score = 1000000 - rect_distance(translated, frame);
                child_local = true;
            }
        }
        if (frame_match) {
            const std::int64_t score = 2000000;
            if (score > child_score) { child_score = score; child_local = false; }
        } else if (has_client && raw.left == client.left && raw.top == client.top && client_size) {
            const std::int64_t score = 1500000;
            if (score > child_score) { child_score = score; child_local = false; }
        } else if (rects_intersect(raw, frame)) {
            const std::int64_t score = 500000 - std::min<std::int64_t>(rect_distance(raw, frame), 499999);
            if (score > child_score) { child_score = score; child_local = false; }
        }
        if (child_score >= 0 && (best_score < 0 || child_score > best_score)) {
            if (best) g_object_unref(best);
            best = child;
            best_score = child_score;
            best_local = child_local;
        } else {
            g_object_unref(child);
        }
    }
    result.accessible = best;
    result.local_coordinates = best_local;
    return result;
}

bool action_has(const ActionInfo& info, const std::vector<std::string>& names) {
    for (const auto& name : info.names)
        for (const auto& wanted : names)
            if (name == wanted) return true;
    for (const auto& name : info.names)
        for (const auto& wanted : names)
            if (name.find(wanted) != std::string::npos) return true;
    return false;
}

void append_unique(json& actions, const char* value) {
    for (const auto& item : actions)
        if (item.is_string() && item.get_ref<const std::string&>() == value) return;
    actions.push_back(value);
}

json build_actions(const ActionInfo& info, AtspiRole role, bool enabled, bool focusable) {
    json actions = json::array();
    if (!enabled) return actions;
    if (info.action && !info.names.empty()) {
        append_unique(actions, "invoke");
        if (role_is_toggle(role) || action_has(info, {"toggle", "check", "uncheck"})) append_unique(actions, "toggle");
        if (role_is_selectable(role) || action_has(info, {"select"})) append_unique(actions, "select");
        if (action_has(info, {"expand"})) append_unique(actions, "expand");
        if (action_has(info, {"collapse"})) append_unique(actions, "collapse");
    }
    if (focusable) append_unique(actions, "focus");
    return actions;
}

bool action_matches_secondary(const std::string& native, const std::string& secondary) {
    if (secondary == "invoke")
        return native == "click" || native == "press" || native == "activate" || native == "invoke" ||
            native == "jump" || native == "open" || native == "default";
    if (secondary == "toggle") return native == "toggle" || native == "check" || native == "uncheck" ||
        native == "click" || native == "press" || native == "activate";
    if (secondary == "select") return native == "select" || native == "activate" || native == "click" ||
        native == "press" || native == "toggle";
    if (secondary == "expand") return native == "expand";
    if (secondary == "collapse") return native == "collapse";
    return false;
}

} // namespace
#endif

struct ElementAx {
#ifdef ACECODE_HAS_ATSPI
    explicit ElementAx(AtspiAccessible* value)
        : accessible(value ? ATSPI_ACCESSIBLE(g_object_ref(value)) : nullptr) {}
    ~ElementAx() { if (accessible) g_object_unref(accessible); }
    AtspiAccessible* accessible = nullptr;
#else
    int unused = 0;
#endif
};

#ifdef ACECODE_HAS_ATSPI
namespace {
std::shared_ptr<ElementAx> make_accessible(AtspiAccessible* accessible) {
    return std::make_shared<ElementAx>(accessible);
}

AtspiAccessible* require_accessible(const Element& element) {
    if (!element.ax || !element.ax->accessible)
        throw Error("stale_element", "The observed control is unavailable. Observe again.");
    return element.ax->accessible;
}
} // namespace

bool atspi_available() {
    static std::once_flag once;
    static bool available = false;
    std::call_once(once, [] {
        if (atspi_init() != 0) return;
        GObjectRef<AtspiAccessible> desktop(atspi_get_desktop(0));
        available = desktop != nullptr;
    });
    return available;
}

json accessibility_for_surface(X11State&, const Surface& surface, std::size_t surface_index,
                               Observation& observation, Clock::time_point deadline) {
    json output{{"tree", ""}, {"elements", json::array()}, {"selected_elements", json::array()}, {"truncated", false}};
    if (!atspi_available()) return output;
    auto* application = find_application(static_cast<pid_t>(surface.window.pid));
    if (!application) return output;
    GObjectRef<AtspiAccessible> application_owner(application);
    auto match = find_surface_root(application, surface);
    GObjectRef<AtspiAccessible> root_owner(match.accessible);
    auto* root = match.accessible;
    if (!root) return output;
    const bool translate_local = match.local_coordinates && valid_rect(surface.window.client_rect);
    const int offset_x = translate_local ? surface.window.client_rect.left : 0;
    const int offset_y = translate_local ? surface.window.client_rect.top : 0;
    std::ostringstream tree;
    std::unordered_set<AtspiAccessible*> visited;
    int document_priority = 0;
    std::size_t text_budget = 24000;
    std::function<void(AtspiAccessible*, int)> visit = [&](AtspiAccessible* accessible, int depth) {
        if (!accessible) return;
        if (observation.elements.size() >= 256 || depth > 12 || Clock::now() >= deadline || text_budget == 0) {
            output["truncated"] = true;
            return;
        }
        if (!visited.insert(accessible).second) return;
        const auto rect_opt = accessible_rect(accessible);
        const Rect ax_rect = rect_opt.value_or(Rect{});
        Rect rect = ax_rect;
        if (rect_opt && translate_local) {
            rect.left += offset_x;
            rect.right += offset_x;
            rect.top += offset_y;
            rect.bottom += offset_y;
        }
        if (depth > 0 && rect_opt && !rects_intersect(rect, surface.window.rect)) return;
        ErrorScope error;
        const auto role = atspi_accessible_get_role(accessible, &error.error);
        auto state_set = states(accessible);
        const auto state = [&](AtspiStateType value) {
            return state_set && atspi_state_set_contains(state_set.get(), value);
        };
        const bool enabled = state(ATSPI_STATE_ENABLED);
        const bool showing = state(ATSPI_STATE_SHOWING);
        const bool focused = state(ATSPI_STATE_FOCUSED);
        const bool focusable = state(ATSPI_STATE_FOCUSABLE);
        const bool editable = state(ATSPI_STATE_EDITABLE);
        const bool selected = state(ATSPI_STATE_SELECTED);
        const bool secure = role == ATSPI_ROLE_PASSWORD_TEXT;
        const std::string role_name = accessible_role_name(accessible, role);
        std::string name = secure ? "[protected]" : accessible_name(accessible, std::min<std::size_t>(1024, text_budget));
        std::string value;
        GObjectRef<AtspiEditableText> editable_text;
        GObjectRef<AtspiValue> native_value;
        if (!secure) {
            editable_text.reset(atspi_accessible_get_editable_text_iface(accessible));
            native_value.reset(atspi_accessible_get_value_iface(accessible));
            value = accessible_text_value(accessible);
            if (value.size() > std::min<std::size_t>(2048, text_budget)) value.resize(std::min<std::size_t>(2048, text_budget));
            text_budget = text_budget > name.size() + value.size() ? text_budget - name.size() - value.size() : 0;
        }
        const bool settable = enabled && !secure &&
            ((editable_text && editable) || native_value != nullptr);
        const auto action_info = read_actions(accessible);
        json actions = build_actions(action_info, role, enabled, focusable);
        const bool intersects = valid_rect(rect) && rects_intersect(rect, surface.window.rect);
        const bool offscreen = !showing || !intersects;
        const auto index = observation.elements.size();
        json item{{"index", index}, {"role", role_name}, {"name", name}, {"value", value},
            {"bounds", element_bounds_json(rect, surface)}, {"surface_window", static_cast<unsigned long>(surface.window.id)},
            {"screenshot_id", surface.screenshot_id}, {"enabled", enabled}, {"offscreen", offscreen},
            {"password", secure}, {"focused", focused}, {"actions", actions}, {"settable", settable}};
        std::string line = std::string(static_cast<std::size_t>(std::min(depth, 12)) * 2, ' ') +
            "[" + std::to_string(index) + "] " + role_name + " " + name;
        if (secure) line += " (password; value redacted)";
        else if (!value.empty()) line += " value=" + value;
        tree << line << '\n';
        if (focused) {
            output["focused_element"] = line;
            if (valid_rect(rect)) {
                observation.focus_rect = rect;
                observation.has_focus_rect = true;
            }
        }
        if (selected && !secure) output["selected_elements"].push_back(line);
        const int priority = secure ? 0 : focused ? 2 : (role == ATSPI_ROLE_TEXT || role == ATSPI_ROLE_ENTRY ||
            role == ATSPI_ROLE_DOCUMENT_WEB || role == ATSPI_ROLE_DOCUMENT_FRAME) ? 1 : 0;
        if (priority > 0 && !value.empty() && priority >= document_priority) {
            output["document_text"] = value;
            document_priority = priority;
        }
        output["elements"].push_back(std::move(item));
        observation.elements.push_back({make_accessible(accessible), rect, ax_rect, surface_index, secure, actions, role_name});
        ErrorScope child_error;
        const auto child_count = atspi_accessible_get_child_count(accessible, &child_error.error);
        for (int child_index = 0; child_index < std::min(child_count, 256); ++child_index) {
            ErrorScope error_child;
            auto* child = atspi_accessible_get_child_at_index(accessible, child_index, &error_child.error);
            if (!child) continue;
            GObjectRef<AtspiAccessible> child_owner(child);
            visit(child, depth + 1);
            if (observation.elements.size() >= 256 || Clock::now() >= deadline || text_budget == 0) {
                output["truncated"] = true;
                break;
            }
        }
    };
    visit(root, 0);
    output["tree"] = tree.str();
    return output;
}

void verify_element(Element& element, const json& request, const Observation& observation) {
    auto* accessible = require_accessible(element);
    const auto current = accessible_rect(accessible);
    if (!current || !same_rect(*current, element.ax_rect) ||
        !has_state(accessible, ATSPI_STATE_ENABLED) || !has_state(accessible, ATSPI_STATE_SHOWING))
        throw Error("stale_element", "The control moved, disappeared, or became unavailable. Observe again.");
    if (request.contains("screenshot_id")) {
        if (!request["screenshot_id"].is_string())
            throw Error("invalid_screenshot", "screenshot_id must be a string.");
        const auto requested = request["screenshot_id"].get<std::string>();
        if (requested.empty() || requested != observation.surfaces.at(element.surface).screenshot_id)
            throw Error("stale_screenshot", "The element belongs to a different observed surface than screenshot_id.");
    }
}

void set_element_value(Element& element, const std::string& value) {
    if (element.secure) throw Error("protected_control", "Protected controls do not support accessibility value operations.");
    auto* accessible = require_accessible(element);
    GObjectRef<AtspiEditableText> editable(atspi_accessible_get_editable_text_iface(accessible));
    ErrorScope error;
    if (editable && has_state(accessible, ATSPI_STATE_EDITABLE)) {
        if (!atspi_editable_text_set_text_contents(editable.get(), value.c_str(), &error.error) || error.error)
            throw Error("unsupported_action", "The control did not accept the new accessibility value.");
        return;
    }
    GObjectRef<AtspiValue> native_value(atspi_accessible_get_value_iface(accessible));
    if (native_value) {
        char* end = nullptr;
        const double parsed = std::strtod(value.c_str(), &end);
        if (!end || *end != '\0' || end == value.c_str() || !std::isfinite(parsed))
            throw Error("invalid_argument", "This accessibility value requires a finite number.");
        error.clear();
        if (!atspi_value_set_current_value(native_value.get(), parsed, &error.error) || error.error)
            throw Error("unsupported_action", "The control did not accept the new accessibility value.");
        return;
    }
    throw Error("unsupported_action", "Element does not support accessibility value assignment.");
}

void perform_element_action(Element& element, const std::string& secondary, X11State&, const Observation&) {
    auto* accessible = require_accessible(element);
    if (std::find(element.actions.begin(), element.actions.end(), secondary) == element.actions.end())
        throw Error("unsupported_action", "Use only secondary actions advertised for this control.");
    if (secondary == "focus") {
        GObjectRef<AtspiComponent> component(atspi_accessible_get_component_iface(accessible));
        ErrorScope error;
        if (!component || !atspi_component_grab_focus(component.get(), &error.error) || error.error)
            throw Error("unsupported_action", "The control could not receive focus.");
        return;
    }
    auto info = read_actions(accessible);
    if (!info.action || info.names.empty())
        throw Error("unsupported_action", "Element does not support this accessibility action.");
    int chosen = -1;
    for (std::size_t i = 0; i < info.names.size(); ++i)
        if (action_matches_secondary(info.names[i], secondary)) { chosen = static_cast<int>(i); break; }
    if (chosen < 0) throw Error("unsupported_action", "The advertised accessibility action is unavailable.");
    ErrorScope error;
    if (!atspi_action_do_action(info.action.get(), chosen, &error.error) || error.error)
        throw Error("unsupported_action", "The accessibility action failed or is no longer available.");
}
#else
bool atspi_available() { return false; }
json accessibility_for_surface(X11State&, const Surface&, std::size_t, Observation&, Clock::time_point) {
    return {{"tree", ""}, {"elements", json::array()}, {"selected_elements", json::array()}, {"truncated", false}};
}
void verify_element(Element&, const json&, const Observation&) {
    throw Error("stale_element", "No accessibility backend is available in this build. Observe again.");
}
void set_element_value(Element&, const std::string&) {
    throw Error("unsupported_action", "No accessibility backend is available in this build.");
}
void perform_element_action(Element&, const std::string&, X11State&, const Observation&) {
    throw Error("unsupported_action", "No accessibility backend is available in this build.");
}
#endif
} // namespace acecode::computer_use::linux_x11
