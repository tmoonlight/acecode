#include "agent_browser_host_linux.hpp"

#include "agent_browser_host_common.hpp"
#include "ipc/agent_browser_runtime.hpp"
#include "page_annotation_host_adapter.hpp"

#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <gtk/gtk.h>

#include <algorithm>
#include <utility>

namespace acecode::desktop {
using namespace agent_browser_common;

namespace {

// 还没显示过的页面(后台会话里智能体开的)也要有正常的尺寸,网页才会按桌面版排版。
constexpr int kHiddenPageWidth = 1280;
constexpr int kHiddenPageHeight = 800;
constexpr auto kIdleAfterAgentCall = std::chrono::seconds(5);
constexpr guint kAnnotationPollMs = 250;

} // namespace

void run_later(unsigned int delay_ms, std::function<void()> task) {
    using Task = std::function<void()>;
    g_timeout_add_full(G_PRIORITY_DEFAULT, delay_ms, +[](gpointer data) -> gboolean {
        (*static_cast<Task*>(data))();
        return G_SOURCE_REMOVE;
    }, std::make_unique<Task>(std::move(task)).release(), +[](gpointer data) {
        std::unique_ptr<Task>(static_cast<Task*>(data));
    });
}

AgentBrowserHost::Impl::Impl(LinuxChromiumWebview* parent, std::int64_t pid,
                             std::string instance_id, StateHandler state_changed,
                             DispatchHandler dispatcher, std::string data_dir)
    : webview(parent),
      desktop_pid(pid),
      desktop_instance_id(std::move(instance_id)),
      acecode_dir(std::move(data_dir)),
      state_handler(std::move(state_changed)),
      dispatch_handler(std::move(dispatcher)) {
    host_state.supported = webview != nullptr;
    if (!webview) {
        host_state.error = "Agent Browser needs an installed Chromium-based browser on Linux";
    }
}

AgentBrowserHost::Impl::~Impl() {
    proxy.stop();
    for (const auto timer : {idle_timer, annotation_timer}) {
        if (timer != 0) g_source_remove(timer);
    }
    for (const auto& [id, page] : pages) close_view(page);
    until_quit_keepalive.reset();
    // 「退出时清除」的数据不留到下次启动。浏览器退出途中还会往里写,等它退干净再删。
    if (webview) {
        webview->run_after_browser_exit([profiles = profiles]() mutable { profiles.remove_leftovers(); });
    }
    cleanup_agent_browser_runtime_manifest(desktop_instance_id, acecode_dir);
}

void AgentBrowserHost::Impl::start() {
    if (!webview) return;
    profiles = AgentBrowserLinuxProfiles(path_from_utf8(webview->user_data_path()));
    run_startup_store_tasks();
    if (!publish_proxy()) return;
    host_state.ready = true;
    emit_state(host_state);
    LOG_INFO("[agent-browser] ready; Desktop proxy published");
}

void AgentBrowserHost::Impl::fail(const std::string& message) {
    LOG_ERROR("[agent-browser] " + message);
    host_state.ready = false;
    host_state.error = message;
    emit_state(host_state);
}

AgentBrowserHost::Impl::PagePtr AgentBrowserHost::Impl::find_page(
    const std::string& requested_page) const {
    const auto found =
        pages.find(requested_page.empty() ? directory.displayed_page_id() : requested_page);
    return found == pages.end() ? nullptr : found->second;
}

std::vector<AgentBrowserState> AgentBrowserHost::Impl::states(
    const std::string& owner_session_id) const {
    std::vector<AgentBrowserState> result;
    for (const auto& id : directory.ordered_page_ids()) {
        const auto page = find_page(id);
        if (!page) continue;
        if (!owner_session_id.empty() && page->state.owner.session_id != owner_session_id) continue;
        result.push_back(page->state);
    }
    return result;
}

void AgentBrowserHost::Impl::update_page(const PagePtr& page,
                                         const std::function<void(AgentBrowserState&)>& update) {
    if (!page || page->closing) return;
    update(page->state);
    emit_state(page->state);
}

void AgentBrowserHost::Impl::emit_state(const AgentBrowserState& state) const {
    if (state_handler) state_handler(state);
}

void AgentBrowserHost::Impl::emit_changed(std::vector<AgentBrowserState> changed) const {
    for (const auto& state : changed) emit_state(state);
}

std::vector<AgentBrowserState> AgentBrowserHost::Impl::sync_agent_target_flags() {
    std::vector<AgentBrowserState> changed;
    for (const auto& [id, page] : pages) {
        const bool target = directory.is_agent_target(id);
        if (page->state.agent_target == target) continue;
        page->state.agent_target = target;
        changed.push_back(page->state);
    }
    return changed;
}

std::string AgentBrowserHost::Impl::create_page(bool shared_with_agent,
                                                const AgentBrowserPageOwner& owner,
                                                bool agent_created, bool background) {
    auto page = std::make_shared<Page>();
    page->id = "browser-" + std::to_string(desktop_pid) + "-" +
               std::to_string(++next_page_sequence);
    page->state.page_id = page->id;
    page->state.supported = true;
    page->state.shared_with_agent = shared_with_agent;
    page->state.owner = owner;
    page->state.background = background;
    page->annotations.share_store(annotation_store_registry.for_session(owner.session_id));
    pages.emplace(page->id, page);
    directory.add_page(page->id, owner, agent_created && !background);
    auto changed = sync_agent_target_flags();
    emit_state(page->state);
    changed.erase(std::remove_if(changed.begin(), changed.end(),
                                 [&page](const AgentBrowserState& state) {
                                     return state.page_id == page->id;
                                 }),
                  changed.end());
    emit_changed(std::move(changed));
    // 智能体替某个会话开的页不抢显示,否则后台会话会把用户正在看的页面挤掉。
    if (!background && (!agent_created || owner.empty())) select_page(page->id, nullptr);
    create_view(page);
    return page->id;
}

bool AgentBrowserHost::Impl::select_page(const std::string& page_id, std::string* error) {
    if (!find_page(page_id) || page_id.empty()) {
        assign_error(error, "Agent Browser page was not found");
        return false;
    }
    directory.set_displayed_page(page_id);
    std::vector<AgentBrowserState> changed;
    for (const auto& [id, page] : pages) {
        const bool active = id == page_id;
        if (page->state.active == active) continue;
        page->state.active = active;
        changed.push_back(page->state);
    }
    emit_changed(std::move(changed));
    for (const auto& [id, page] : pages) apply_bounds(page);
    return true;
}

bool AgentBrowserHost::Impl::close_page(const std::string& requested_page,
                                        std::string* closed_page_id, std::string* error) {
    const auto page = find_page(requested_page);
    if (!page) {
        assign_error(error, "Agent Browser page was not found");
        return false;
    }
    close_view(page);
    page->annotations.replace_document();
    page->closing = true;
    const bool was_displayed = directory.displayed_page_id() == page->id;
    const auto next_displayed = directory.next_displayed_after_close(page->id);
    pages.erase(page->id);
    directory.remove_page(page->id);
    page->state.ready = false;
    page->state.loading = false;
    page->state.visible = false;
    page->state.active = false;
    page->state.agent_target = false;
    page->state.closed = true;
    emit_state(page->state);
    emit_changed(sync_agent_target_flags());
    for (auto& command : std::exchange(page->queued, {})) {
        finish_proxy_call(command.pending, {{"ok", false}, {"page_id", page->id},
                                            {"error", "Agent Browser page was closed"}});
    }
    if (was_displayed && !next_displayed.empty()) select_page(next_displayed, nullptr);
    if (closed_page_id) *closed_page_id = page->id;
    LOG_INFO("[agent-browser] page closed: " + page->id);
    return true;
}

void AgentBrowserHost::Impl::apply_bounds(const PagePtr& page) {
    if (!page || !page->webview) return;
    const auto& bounds = page->requested_bounds;
    const bool has_size = bounds.width > 0 && bounds.height > 0;
    const bool show = page->state.active && bounds.visible &&
                      (parent_visible || !surface.in_main()) && has_size &&
                      page->state.content_state == kAgentBrowserContentStateLive;
    if (has_size) {
        page->webview->set_bounds(bounds.x, bounds.y, bounds.width, bounds.height);
    } else {
        const int scale = gtk_widget_get_scale_factor(GTK_WIDGET(webview->window()));
        page->webview->set_bounds(0, 0, kHiddenPageWidth * scale, kHiddenPageHeight * scale);
    }
    if (show) {
        page->webview->set_occlusions(bounds.occlusion_rects);
        page->webview->set_input_enabled(!bounds.interaction_blocked);
    }
    page->webview->set_visible(show);
    if (page->state.visible != show) {
        update_page(page, [show](AgentBrowserState& state) { state.visible = show; });
    }
}

void AgentBrowserHost::Impl::keep_drawing(const PagePtr& page) {
    page->last_agent_call = std::chrono::steady_clock::now();
    if (!page->drawing_while_hidden && page->webview) {
        page->drawing_while_hidden = true;
        page->webview->set_drawing_while_hidden(true);
    }
    if (idle_timer == 0) {
        idle_timer = g_timeout_add_seconds(1, +[](gpointer self) -> gboolean {
            static_cast<Impl*>(self)->rest_idle_pages();
            return static_cast<Impl*>(self)->idle_timer != 0;
        }, this);
    }
}

void AgentBrowserHost::Impl::rest_idle_pages() {
    const auto now = std::chrono::steady_clock::now();
    bool any_busy = false;
    for (const auto& [id, page] : pages) {
        if (!page->drawing_while_hidden) continue;
        if (page->agent_calls > 0 || now - page->last_agent_call < kIdleAfterAgentCall) {
            any_busy = true;
            continue;
        }
        page->drawing_while_hidden = false;
        if (page->webview) page->webview->set_drawing_while_hidden(false);
    }
    // 返回后由定时器自己移除。
    if (!any_busy) idle_timer = 0;
}

// ---- 对外接口 ----

AgentBrowserHost::AgentBrowserHost(void* parent_window, std::int64_t desktop_pid,
                                   std::string desktop_instance_id, StateHandler state_handler,
                                   DispatchHandler dispatch_handler, std::string acecode_dir)
    : impl_(std::make_shared<Impl>(static_cast<LinuxChromiumWebview*>(parent_window), desktop_pid,
                                   std::move(desktop_instance_id), std::move(state_handler),
                                   std::move(dispatch_handler), std::move(acecode_dir))) {
    impl_->start();
}

AgentBrowserHost::~AgentBrowserHost() = default;

bool AgentBrowserHost::supported() const { return impl_->host_state.supported; }

AgentBrowserState AgentBrowserHost::state(const std::string& page_id) const {
    const auto page = impl_->find_page(page_id);
    return page ? page->state : impl_->host_state;
}

std::vector<AgentBrowserState> AgentBrowserHost::states(const std::string& owner_session_id) const {
    return impl_->states(owner_session_id);
}

std::string AgentBrowserHost::active_page_id() const {
    return impl_->directory.displayed_page_id();
}

std::string AgentBrowserHost::create_page(std::string* error, const AgentBrowserPageOwner& owner) {
    if (!supported()) {
        assign_error(error, impl_->host_state.error);
        return {};
    }
    return impl_->create_page(false, owner, false, false);
}

bool AgentBrowserHost::close_page(const std::string& page_id, std::string* error) {
    return impl_->close_page(page_id, nullptr, error);
}

bool AgentBrowserHost::select_page(const std::string& page_id, std::string* error) {
    return impl_->select_page(page_id, error);
}

bool AgentBrowserHost::set_bounds(const std::string& page_id, const AgentBrowserBounds& bounds,
                                  std::string* error) {
    if (!valid_agent_browser_bounds(bounds, error)) return false;
    const auto page = impl_->find_page(page_id);
    if (!page) {
        assign_error(error, "Agent Browser page was not found");
        return false;
    }
    const auto route = impl_->surface.route_layout(bounds.surface_window, bounds.visible);
    if (!route.apply || agent_browser_layout_is_stale(bounds, page->requested_bounds)) return true;
    if (route.move) move_surface(route.target);
    page->requested_bounds = bounds;
    impl_->apply_bounds(page);
    return true;
}

bool AgentBrowserHost::navigate(const std::string& page_id, const std::string& input,
                                std::string* error) {
    return impl_->navigate(page_id, input, error);
}

bool AgentBrowserHost::go_back(const std::string& page_id, std::string* error) {
    const auto page = impl_->find_page(page_id);
    if (page && impl_->go_to_entry(page, page->back_entry)) return true;
    assign_error(error, "Agent Browser cannot go back");
    return false;
}

bool AgentBrowserHost::go_forward(const std::string& page_id, std::string* error) {
    const auto page = impl_->find_page(page_id);
    if (page && impl_->go_to_entry(page, page->forward_entry)) return true;
    assign_error(error, "Agent Browser cannot go forward");
    return false;
}

bool AgentBrowserHost::reload(const std::string& page_id, std::string* error) {
    const auto page = impl_->find_page(page_id);
    if (page && page->webview) {
        page->webview->send_command("Page.reload", "{}");
        return true;
    }
    assign_error(error, "Agent Browser page is still starting");
    return false;
}

bool AgentBrowserHost::focus(const std::string& page_id, std::string* error) {
    const auto page = impl_->find_page(page_id);
    if (page && page->webview) {
        page->webview->focus();
        return true;
    }
    assign_error(error, "Agent Browser page is still starting");
    return false;
}

bool AgentBrowserHost::set_shared_with_agent(const std::string& page_id, bool shared,
                                             std::string* error) {
    const auto page = impl_->find_page(page_id);
    if (!page) {
        assign_error(error, "Agent Browser page was not found");
        return false;
    }
    impl_->update_page(page, [shared](AgentBrowserState& state) { state.shared_with_agent = shared; });
    return true;
}

bool AgentBrowserHost::toggle_element_selection(const std::string& page_id, std::string* error) {
    return impl_->toggle_element_selection(page_id, error);
}

void AgentBrowserHost::annotation_command(const std::string& page_id,
                                          const std::string& command_json,
                                          std::function<void(std::string)> completion) {
    annotation_dispatch(impl_, page_id, command_json, std::move(completion));
    if (impl_->annotation_timer == 0) {
        impl_->annotation_timer = g_timeout_add(kAnnotationPollMs, +[](gpointer data) -> gboolean {
            auto* self = static_cast<Impl*>(data);
            if (self->annotation_poller.tick()) return G_SOURCE_CONTINUE;
            self->annotation_timer = 0;
            return G_SOURCE_REMOVE;
        }, impl_.get());
    }
}

std::string AgentBrowserHost::console_logs(const std::string& page_id, std::string* error) const {
    const auto page = impl_->find_page(page_id);
    if (!page) {
        assign_error(error, "Agent Browser page was not found");
        return {};
    }
    std::string joined;
    for (const auto& entry : page->console_logs) {
        if (!joined.empty()) joined.push_back('\n');
        joined += entry;
    }
    return joined;
}

bool AgentBrowserHost::open_developer_tools(const std::string& page_id, std::string* error) {
    const auto page = impl_->find_page(page_id);
    if (page && page->webview) {
        page->webview->open_developer_tools();
        return true;
    }
    assign_error(error, "Agent Browser page is still starting");
    return false;
}

void AgentBrowserHost::refresh_layout() {
    for (const auto& [id, page] : impl_->pages) impl_->apply_bounds(page);
}

void AgentBrowserHost::set_parent_visible(bool visible) {
    impl_->parent_visible = visible;
    refresh_layout();
}

void AgentBrowserHost::hide(const std::string& page_id, void* caller) {
    if (!impl_->surface.accepts_hide(caller)) return;
    for (const auto& [id, page] : impl_->pages) {
        if (!page_id.empty() && id != page_id) continue;
        page->requested_bounds.visible = false;
        impl_->apply_bounds(page);
    }
}

void AgentBrowserHost::release_surface_window(void* window) {
    if (impl_->surface.release(window)) move_surface(nullptr);
}

void AgentBrowserHost::move_surface(void* target) {
    // 旧窗口送来的布局全部作废,由新窗口重新显示。
    for (const auto& [id, page] : impl_->pages) {
        page->requested_bounds.visible = false;
        impl_->apply_bounds(page);
        if (page->webview) page->webview->move_to_window(target);
    }
    impl_->surface.moved(target);
}

std::string AgentBrowserHost::cookie_mode() const {
    return agent_browser_cookie_mode_name(impl_->cookie_mode);
}

bool AgentBrowserHost::set_cookie_mode(const std::string& mode, std::string* error) {
    return impl_->set_cookie_mode(mode, error);
}

bool AgentBrowserHost::clear_browsing_data(const std::string& page_id, std::string* error) {
    return impl_->clear_browsing_data(page_id, error);
}

void AgentBrowserHost::process_store_tasks() { impl_->process_store_tasks(); }

void AgentBrowserHost::set_storage_event_handler(StorageEventHandler handler) {
    impl_->storage_handler = std::move(handler);
}

} // namespace acecode::desktop
