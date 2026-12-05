#include "panel_window_state.hpp"

#include "utils/logger.hpp"
#include "utils/state_file.hpp"
#include "window_bounds_state.hpp"

namespace acecode::desktop {

namespace {

constexpr const char* kStateKey = "desktop_panel_window";

} // namespace

std::optional<SavedDesktopWindowBounds> read_panel_window_bounds() {
    const auto state = read_state_json();
    const auto it = state.find(kStateKey);
    if (it == state.end()) return std::nullopt;
    return parse_desktop_window_bounds(*it);
}

void write_panel_window_bounds(const SavedDesktopWindowBounds& bounds) {
    const auto value = desktop_window_bounds_json(bounds);
    if (!update_state_json([&value](nlohmann::json& state) {
            state[kStateKey] = value;
            return true;
        })) {
        LOG_WARN("[desktop] failed to save panel window bounds to state.json");
    }
}

} // namespace acecode::desktop
