#pragma once

// Linux 内嵌浏览器宿主的内部结构,只给 agent_browser_host_linux*.cpp 用。
//
// 与另外两个平台的差别:每一页是 Chromium 自己的一个窗口(LinuxChromiumView),全部经
// DevTools 协议控制;只有用 Chromium 显示界面时才支持(docs/desktop-shell/linux-chromium.md)。
//
// 所有函数都只在 GTK 主线程上运行,因此没有锁。

#include "agent_browser_host.hpp"

#include "agent_browser_capture.hpp"
#include "agent_browser_cookie_jars.hpp"
#include "agent_browser_linux_profiles.hpp"
#include "agent_browser_page_load.hpp"
#include "agent_browser_proxy_request.hpp"
#include "agent_browser_proxy_socket.hpp"
#include "agent_browser_surface_window.hpp"
#include "linux_chromium_webview.hpp"
#include "page_annotation_poller.hpp"
#include "page_annotation_session.hpp"

#include <chrono>
#include <map>
#include <set>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace acecode::desktop {

// 过一会儿在主线程上执行一次。
void run_later(unsigned int delay_ms, std::function<void()> task);

struct AgentBrowserHost::Impl : std::enable_shared_from_this<AgentBrowserHost::Impl> {
    struct QueuedCommand {
        std::string method;
        nlohmann::json params;
        std::shared_ptr<PendingProxyCall> pending;
    };

    // webview / annotations / closing / store 的名字与另外两个平台一致,批注的公共模板
    // (page_annotation_host_*.hpp)要用。
    struct Page {
        std::string id;
        PageAnnotationSession annotations;
        AgentBrowserState state;
        AgentBrowserBounds requested_bounds;
        bool closing = false;
        // 视图建好、存储也准备好之前为空;期间的命令排队。
        std::shared_ptr<LinuxChromiumView> webview;
        // 已经建好,正在等它打开初始的空白页。
        std::shared_ptr<LinuxChromiumView> starting;
        // 分叉出来的会话第一次用浏览器:先从这个会话复制 Cookie。
        std::string seed_from;
        std::vector<QueuedCommand> queued;
        // 每次(重新)建视图加一,迟到的回调按它丢弃。
        std::uint64_t generation = 0;
        AgentBrowserPageLoad load;
        AgentBrowserCookieStoreKey store;
        // 换存储重建时记下的地址,建好后打开。
        std::string restore_url;
        std::vector<std::string> console_logs;
        std::size_t console_total = 0;
        std::uint64_t selection_generation = 0;
        // 前进后退对应的历史记录编号,0 表示不能走。
        int back_entry = 0;
        int forward_entry = 0;
        // 智能体的命令还没回来的条数,以及最近一次的时间:这期间让看不见的页面照常画。
        int agent_calls = 0;
        std::chrono::steady_clock::time_point last_agent_call{};
        bool drawing_while_hidden = false;
    };
    using PagePtr = std::shared_ptr<Page>;
    using EvaluationResult = std::function<void(bool, nlohmann::json)>;

    Impl(LinuxChromiumWebview* parent, std::int64_t pid, std::string instance_id,
         StateHandler state_changed, DispatchHandler dispatcher, std::string data_dir);
    ~Impl();

    // 用独立的 start:要先有 shared_ptr 才能发 weak_ptr。
    void start();
    void fail(const std::string& message);

    // ---- 页面簿记(agent_browser_host_linux.cpp) ----
    PagePtr find_page(const std::string& requested_page) const;
    std::vector<AgentBrowserState> states(const std::string& owner_session_id = {}) const;
    void update_page(const PagePtr& page, const std::function<void(AgentBrowserState&)>& update);
    void emit_state(const AgentBrowserState& state) const;
    void emit_changed(std::vector<AgentBrowserState> changed) const;
    std::vector<AgentBrowserState> sync_agent_target_flags();
    std::string create_page(bool shared_with_agent, const AgentBrowserPageOwner& owner,
                            bool agent_created, bool background);
    bool select_page(const std::string& page_id, std::string* error);
    bool close_page(const std::string& requested_page, std::string* closed_page_id,
                    std::string* error);
    void apply_bounds(const PagePtr& page);
    // 截图和点击在看不见的页面上会一直等不到画面,用着的时候让它照常画。
    void keep_drawing(const PagePtr& page);
    void rest_idle_pages();

    // ---- 视图与事件(agent_browser_host_linux_page.cpp) ----
    void create_view(const PagePtr& page);
    void start_page(const PagePtr& page, std::shared_ptr<LinuxChromiumView> view);
    void page_ready(const PagePtr& page);
    void page_failed(const PagePtr& page, const std::string& message);
    void close_view(const PagePtr& page);
    // 关掉视图再按当前存储重建,回到原来的地址(后退历史会丢)。
    void rebuild_page(const PagePtr& page);
    void on_page_event(const PagePtr& page, const std::string& method,
                       const std::string& params_json);
    void apply_load(const PagePtr& page, const AgentBrowserLoadUpdate& update);
    void append_console_log(const PagePtr& page, const std::string& entry);
    void set_title(const PagePtr& page, const std::string& title);
    void refresh_history(const PagePtr& page, int attempts = 10);
    void refresh_favicon(const PagePtr& page);
    bool navigate(const std::string& page_id, const std::string& input, std::string* error);
    bool go_to_entry(const PagePtr& page, int entry_id);
    bool toggle_element_selection(const std::string& page_id, std::string* error);
    // 在批注自己的隔离世界里执行。sequence 过期、active() 为假时按失败处理。
    void evaluate_annotation(const PagePtr& page, std::uint64_t sequence, std::string expression,
                             EvaluationResult completion, browser_capture::Current active = {});

    // ---- Cookie 存储(agent_browser_host_linux_store.cpp) ----
    void run_startup_store_tasks();
    // 建视图之前:该清空的清空。返回要从哪个会话复制 Cookie(空 = 不用)。
    std::string prepare_store(const AgentBrowserCookieStoreKey& key);
    void seed_cookies(const std::string& parent_session_id,
                      const std::shared_ptr<LinuxChromiumView>& target,
                      std::function<void()> done);
    void ensure_until_quit_keepalive();
    std::vector<AgentBrowserPageStoreBinding> page_store_bindings() const;
    bool set_cookie_mode(const std::string& name, std::string* error);
    bool clear_browsing_data(const std::string& page_id, std::string* error);
    void process_store_tasks();
    // 清空一份存储;浏览器还在收尾,过几秒再补清一次。
    void clear_store(const AgentBrowserCookieStoreKey& key);
    void emit_storage_event(AgentBrowserStorageEvent event) const;

    // ---- 智能体代理(agent_browser_host_linux_proxy.cpp) ----
    bool publish_proxy();
    void execute_proxy_request(const nlohmann::json& request,
                               const std::shared_ptr<PendingProxyCall>& pending);
    std::string resolve_agent_page_id(const std::string& requested_page,
                                      const AgentBrowserPageOwner& owner, bool allow_create);
    void set_agent_target(const AgentBrowserPageOwner& owner, const std::string& page_id);
    void run_agent_command(const PagePtr& page, const std::string& method,
                           const nlohmann::json& params,
                           const std::shared_ptr<PendingProxyCall>& pending);
    void capture_screenshot(const PagePtr& page, const nlohmann::json& params,
                            const std::shared_ptr<PendingProxyCall>& pending,
                            const std::string& annotation_validation = {});

    LinuxChromiumWebview* webview = nullptr;
    std::int64_t desktop_pid = 0;
    std::string desktop_instance_id;
    std::string acecode_dir;
    StateHandler state_handler;
    DispatchHandler dispatch_handler;
    StorageEventHandler storage_handler;
    AgentBrowserState host_state;
    bool parent_visible = true;
    // 全部页面的视图挂在哪个窗口(空 = 主窗口,否则是面板窗口的 GtkWindow*)。
    AgentBrowserSurfaceWindow surface;

    std::unordered_map<std::string, PagePtr> pages;
    AgentBrowserPageDirectory directory;
    std::uint64_t next_page_sequence = 0;
    // 会话级批注记录:页签关掉后记录还在,所以挂在宿主上。
    SessionAnnotationStoreRegistry annotation_store_registry;
    AnnotationPoller annotation_poller;

    AgentBrowserCookieMode cookie_mode = AgentBrowserCookieMode::Shared;
    AgentBrowserLinuxProfiles profiles;
    // 本次运行已经准备好的按会话存储。
    std::set<std::string> prepared_sessions;
    // 「退出时清除」档下没有过期时间的 Cookie 只活在内存里,最后一页关掉就没了;留一个
    // 看不见的页面保住它,关掉所有页面再打开仍是登录状态。
    std::shared_ptr<LinuxChromiumView> until_quit_keepalive;
    bool until_quit_keepalive_requested = false;

    // GLib 定时器的编号,0 表示没有。
    unsigned int idle_timer = 0;
    unsigned int annotation_timer = 0;
    AgentBrowserProxySocket proxy;
};

} // namespace acecode::desktop
