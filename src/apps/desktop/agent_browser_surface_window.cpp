#include "agent_browser_surface_window.hpp"

#include "agent_browser_host.hpp"

namespace acecode::desktop {

AgentBrowserSurfaceWindow::AgentBrowserSurfaceWindow(void* main_window)
    : main_(main_window), current_(main_window) {}

void* AgentBrowserSurfaceWindow::normalize(void* window) const {
    return window ? window : main_;
}

AgentBrowserSurfaceRoute AgentBrowserSurfaceWindow::route_layout(void* caller,
                                                                bool visible) const {
    void* from = normalize(caller);
    if (from == current_) return {true, false, current_};
    if (!visible) return {false, false, current_};
    return {true, true, from};
}

void AgentBrowserSurfaceWindow::moved(void* target) {
    current_ = normalize(target);
}

bool AgentBrowserSurfaceWindow::accepts_hide(void* caller) const {
    return normalize(caller) == current_;
}

bool AgentBrowserSurfaceWindow::release(void* window) {
    if (!window || window == main_ || window != current_) return false;
    current_ = main_;
    return true;
}

bool agent_browser_layout_is_stale(const AgentBrowserBounds& incoming,
                                   const AgentBrowserBounds& previous) {
    if (incoming.surface_window != previous.surface_window) return false;
    return incoming.layout_revision != 0 && previous.layout_revision != 0 &&
           incoming.layout_revision < previous.layout_revision;
}

} // namespace acecode::desktop
