#include "panel_agent_browser_bridge.hpp"

#include "agent_browser_host.hpp"
#include "web_host.hpp"

#include <utility>

namespace acecode::desktop {

acecode::LifetimeToken install_panel_agent_browser_bridge(WebHost& host,
                                                         AgentBrowserHost& browser) {
    acecode::LifetimeToken lifetime;
    if (!browser.supported()) return lifetime;
    WebHost::PanelWindowEvents events;
    events.released = [browser = lifetime.ref(browser)](void* window) {
        browser.with([window](AgentBrowserHost& current) {
            current.release_surface_window(window);
        });
    };
    events.restored = [browser = lifetime.ref(browser)](void*) {
        browser.with([](AgentBrowserHost& current) { current.refresh_layout(); });
    };
    host.enable_panel_window_bindings(std::move(events));
    return lifetime;
}

} // namespace acecode::desktop
