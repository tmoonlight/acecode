#include "native_backend.hpp"
#include "linux_native.hpp"
#ifdef ACECODE_HAS_KWIN_WAYLAND
#include "linux_kwin.hpp"
#endif
#include "config/vocab/pointer_appearance.hpp"

#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>
#include <string>

namespace acecode::computer_use {
namespace {
using linux_x11::Clock;
using linux_x11::Element;
using linux_x11::Error;
using linux_x11::Observation;
using linux_x11::PointerOverlay;
using linux_x11::Rect;
using linux_x11::Surface;
using linux_x11::WindowInfo;
using linux_x11::X11State;
using json = nlohmann::json;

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
    if (!request[key].is_boolean())
        throw Error("invalid_argument", std::string(key) + " must be a boolean.");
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

} // namespace

struct NativeBackend::Impl {
    X11State x11;
    PointerOverlay overlay;
#ifdef ACECODE_HAS_KWIN_WAYLAND
    std::unique_ptr<linux_x11::KWinBackend> kwin;
#endif
    Observation observed;
    std::string nonce = make_nonce();
    std::uint64_t generation = 0;

    Impl() : overlay(x11) {
#ifdef ACECODE_HAS_KWIN_WAYLAND
        kwin = std::make_unique<linux_x11::KWinBackend>(x11);
        if (!kwin->available()) kwin.reset();
#endif
    }
    ~Impl() {
        linux_x11::revoke_input(x11);
        overlay.hide();
    }

    void require_desktop() { x11.ensure_ok(); }

    json observe(const json& request) {
        observed = {};
        require_desktop();
        const auto window_id = parse_window_id(request);
        const bool include_screenshot = parse_bool(request, "include_screenshot", 1) != 0;
        const bool include_text = parse_bool(request, "include_text", 1) != 0;
        const auto root = linux_x11::requested_window_info(x11, window_id);
        std::size_t total_surfaces = 0;
        const auto relationships = linux_x11::relationship_fingerprint(x11, root, &total_surfaces);
        auto related = linux_x11::related_surfaces(x11, root);
        if (related.empty() || related.front().window.id != root.id)
            throw Error("window_unavailable", "The selected window is no longer visible.");
        Observation next;
        next.id = nonce + "-" + std::to_string(++generation);
        next.relationships = relationships;
        next.surfaces = related;
        json warnings = json::array();
        if (total_surfaces > 4)
            warnings.push_back("Only the main window and three topmost related surfaces were included. Select a specific returned window to inspect others.");
        for (auto& surface : next.surfaces) {
            const auto size = linux_x11::image_size(linux_x11::rect_width(surface.window.rect),
                linux_x11::rect_height(surface.window.rect));
            surface.width = size.first;
            surface.height = size.second;
            if (surface.width <= 0 || surface.height <= 0)
                throw Error("invalid_capture_geometry", "The selected window has invalid dimensions.");
        }
        json output{{"window", linux_x11::describe_json(root)}, {"observation_id", next.id},
            {"coordinate_space", "screenshot_pixels"}, {"geometry", linux_x11::geometry_json(next.surfaces.front())},
            {"screenshots", json::array()}, {"surfaces", json::array()}, {"accessibility", nullptr},
            {"instruction", "Use this observation_id with the original window id for one action, then observe again. For multiple images, select screenshot_id explicitly. Each image and accessibility element has its own surface coordinates."}};
        json attachments = json::array();
        std::size_t attachment_bytes = 0;
        constexpr std::size_t max_attachment_bytes = 24 * 1024 * 1024;
        const auto capture_deadline = Clock::now() + std::chrono::seconds(6);
        overlay.suppress(true);
        struct Suppression {
            PointerOverlay& overlay;
            ~Suppression() { overlay.suppress(false); }
        } suppression{overlay};
        for (std::size_t index = 0; index < next.surfaces.size(); ++index) {
            auto& surface = next.surfaces[index];
            json descriptor = linux_x11::geometry_json(surface);
            descriptor["window"] = static_cast<unsigned long>(surface.window.id);
            descriptor["relation"] = surface.relation;
            descriptor["zIndex"] = index;
            if (include_screenshot) {
                try {
                    if (Clock::now() >= capture_deadline)
                        throw Error("capture_budget", "Shared capture time budget exhausted.");
                    auto captured = linux_x11::capture_surface(x11, overlay, surface, next.id, index);
                    for (auto& item : captured.descriptor.items()) descriptor[item.key()] = item.value();
                    const auto bytes = captured.attachment.value("data_url", std::string()).size();
                    if (bytes > max_attachment_bytes - attachment_bytes)
                        throw Error("capture_budget", "Shared screenshot byte budget exhausted.");
                    attachment_bytes += bytes;
                    output["screenshots"].push_back(descriptor);
                    attachments.push_back(std::move(captured.attachment));
                } catch (const Error& error) {
                    surface.screenshot_id.clear();
                    descriptor["capture_error"] = error.what();
                    json warning{{"window", static_cast<unsigned long>(surface.window.id)},
                        {"error", error.code}, {"message", error.what()}};
                    descriptor["capture_error_code"] = error.code;
                    warnings.push_back(std::move(warning));
                }
            }
            output["surfaces"].push_back(std::move(descriptor));
        }
        if (include_text) {
            json accessible{{"tree", ""}, {"elements", json::array()},
                {"selected_elements", json::array()}, {"truncated", false}};
            const auto accessibility_deadline = Clock::now() + std::chrono::seconds(2);
            for (std::size_t offset = next.surfaces.size(); offset > 0; --offset) {
                const auto index = offset - 1;
                const auto element_start = next.elements.size();
                try {
                    auto part = linux_x11::accessibility_for_surface(x11, next.surfaces[index], index,
                        next, accessibility_deadline);
                    accessible["tree"] = accessible["tree"].get<std::string>() +
                        "Surface " + std::to_string(static_cast<unsigned long>(next.surfaces[index].window.id)) +
                        " screenshot=" + next.surfaces[index].screenshot_id + "\n" +
                        part.value("tree", std::string());
                    for (auto& element : part["elements"]) accessible["elements"].push_back(std::move(element));
                    for (auto& selected : part["selected_elements"]) accessible["selected_elements"].push_back(std::move(selected));
                    for (const char* key : {"focused_element", "selected_text", "document_text"}) {
                        if (!part.contains(key)) continue;
                        if (!accessible.contains(key) || std::string(key) == "focused_element")
                            accessible[key] = std::move(part[key]);
                    }
                    accessible["truncated"] = accessible["truncated"].get<bool>() ||
                        part.value("truncated", false);
                } catch (const Error& error) {
                    next.elements.resize(element_start);
                    warnings.push_back({{"window", static_cast<unsigned long>(next.surfaces[index].window.id)},
                        {"accessibility_error", error.what()}});
                }
            }
            output["accessibility"] = std::move(accessible);
        }
        if (include_screenshot && output["screenshots"].empty() && (!include_text || next.elements.empty()))
            throw Error("capture_unavailable",
                warnings.empty() || !warnings[0].is_object() || !warnings[0].contains("message")
                    ? "No requested surface could be captured and no readable accessibility observation is available. Expose the target and observe again."
                    : warnings[0]["message"].get<std::string>());
        linux_x11::validate_surfaces(x11, next);
        next.foreground = linux_x11::active_window(x11);
        next.focus = linux_x11::input_focus(x11);
        if (!warnings.empty()) output["warnings"] = std::move(warnings);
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
        require_desktop();
        linux_x11::validate_surfaces(x11, observed);
        if (request_screenshot_id(request)) {
            const auto requested = screenshot_id_value(request);
            if (std::none_of(observed.surfaces.begin(), observed.surfaces.end(), [&](const Surface& surface) {
                    return !surface.screenshot_id.empty() && surface.screenshot_id == requested;
                }))
                throw Error("stale_screenshot", "Screenshot does not belong to this observation.");
        }
    }

    json dispatch(const json& request) {
        if (!request.is_object())
            throw Error("invalid_argument", "Computer Use request must be a JSON object.");
        const auto action = required_string(request, "action", 80);
#ifdef ACECODE_HAS_KWIN_WAYLAND
        if (kwin) return kwin->dispatch(request);
#endif
        std::string pointer_style = pointer_appearance::kDefaultStyle;
        std::string pointer_color = pointer_appearance::kDefaultColor;
        if (request.contains("pointer_appearance") && request["pointer_appearance"].is_object()) {
            const auto& appearance = request["pointer_appearance"];
            if (appearance.contains("style") && appearance["style"].is_string() &&
                pointer_appearance::valid_style(appearance["style"].get<std::string>()))
                pointer_style = appearance["style"].get<std::string>();
            if (appearance.contains("color") && appearance["color"].is_string())
                pointer_color = pointer_appearance::normalize_color(appearance["color"].get<std::string>())
                    .value_or(pointer_appearance::kDefaultColor);
        }
        overlay.configure(pointer_style, pointer_color);
        if (action == "release") {
            observed = {};
            overlay.hide();
            linux_x11::revoke_input(x11);
            return {{"success", true}, {"output", "Observation released."}};
        }
        if (action == "list_windows") {
            require_desktop();
            json windows = json::array();
            for (const auto& window : linux_x11::list_managed_windows(x11))
                windows.push_back(linux_x11::describe_json(window));
            return {{"success", true}, {"output", {{"windows", std::move(windows)}}}};
        }
        if (action == "list_apps") {
            require_desktop();
            return {{"success", true}, {"output", linux_x11::list_apps(x11)}};
        }
        if (action == "get_window") {
            require_desktop();
            const auto window_id = parse_window_id(request);
            const auto window = linux_x11::requested_window_info(x11, window_id, true);
            if (request.contains("app")) {
                const auto expected = required_string(request, "app", 32768);
                if (expected != window.app && expected != window.executable)
                    throw Error("window_app_mismatch", "Window no longer belongs to the requested application.");
            }
            return {{"success", true}, {"output", {{"window", linux_x11::describe_json(window)},
                {"requires_observation", true}}}};
        }
        if (action == "get_window_state") return observe(request);
        if (action == "launch_app") {
            const auto app = required_string(request, "app", 32768);
            require_desktop();
            observed = {};
            overlay.hide();
            return {{"success", true}, {"output", linux_x11::launch_app(x11, app)}};
        }
        if (action == "activate_window") {
            require_desktop();
            const auto window_id = parse_window_id(request);
            const auto window = linux_x11::requested_window_info(x11, window_id, true);
            observed = {};
            overlay.hide();
            linux_x11::activate_window(x11, window);
            return {{"success", true}, {"output", {{"window", linux_x11::describe_json(window)},
                {"requires_observation", true}}}};
        }
        static const std::set<std::string> actions{"click", "type_text", "press_key", "scroll",
            "drag", "set_value", "perform_secondary_action"};
        if (!actions.count(action))
            throw Error("unsupported_action", "Unknown Computer Use action.");
        validate_observation(request);
        linux_x11::input_action(action, request, x11, observed, overlay);
        return {{"success", true}, {"output", {{"action", action},
            {"window", linux_x11::describe_json(observed.surfaces.front().window)},
            {"requires_observation", true}}}};
    }
};

NativeBackend::NativeBackend() : impl_(std::make_unique<Impl>()) {}
NativeBackend::~NativeBackend() = default;

void NativeBackend::tick() {
    if (!impl_) return;
#ifdef ACECODE_HAS_KWIN_WAYLAND
    if (impl_->kwin) { impl_->kwin->tick(); return; }
#endif
    impl_->overlay.tick();
}

json NativeBackend::dispatch(const json& request) {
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

namespace linux_x11 {
json probe_availability() {
#ifdef ACECODE_HAS_KWIN_WAYLAND
    const auto kwin = kwin_probe_availability();
    if (kwin.value("ready", false)) return kwin;
#endif
    X11State state;
    json result{{"supported", true}, {"ready", false}, {"display_server", "none"},
        {"accessibility", "not_required"}, {"screen_recording", "not_required"},
        {"atspi", "unknown"}, {"session_type", "unknown"}};
    if (!state.ok()) {
        result["error"] = state.error_code;
        result["message"] = state.error_message;
        return result;
    }
    result["display_server"] = "x11";
    const char* session = std::getenv("XDG_SESSION_TYPE");
    result["session_type"] = session && std::string(session) == "wayland" ? "xwayland" :
        (session && *session ? session : "x11");
    result["extensions"] = {{"xtest", state.has_xtest}, {"composite", state.has_composite},
        {"xfixes", state.has_xfixes}, {"xshape", state.has_xshape}, {"xrandr", state.has_xrandr}};
    result["atspi"] = atspi_available() ? "available" : "unavailable";
    if (!state.has_xtest) {
        result["error"] = "COMPUTER_USE_CAPABILITY_MISSING";
        result["message"] = "The XTest extension is required for Computer Use input.";
        return result;
    }
    result["ready"] = true;
    return result;
}
} // namespace linux_x11
} // namespace acecode::computer_use
