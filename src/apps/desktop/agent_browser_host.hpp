#pragma once

#include "agent_browser_page_directory.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace acecode::desktop {

inline constexpr const char kAgentBrowserDefaultTitle[] = u8"新标签页";
inline constexpr const char kAgentBrowserContentStateEmpty[] = "empty";
inline constexpr const char kAgentBrowserContentStateLoading[] = "loading";
inline constexpr const char kAgentBrowserContentStateLive[] = "live";
inline constexpr const char kAgentBrowserContentStateNavigationError[] =
    "navigation_error";
inline constexpr const char kAgentBrowserContentStateProcessFailed[] =
    "process_failed";
inline constexpr std::size_t kAgentBrowserMaxOcclusionRects = 64;

struct AgentBrowserOcclusionRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    // Corner radius in surface pixels. Overlay cards and toolbars are rounded,
    // so a plain rectangular hole would expose the WebUI background at their
    // corners. 0 keeps the legacy rectangular hole.
    int radius = 0;
    // Bitmask of corners that the surface edge cut instead of the overlay
    // (1 top-left, 2 top-right, 4 bottom-right, 8 bottom-left). Rounding a cut
    // corner paints a quarter circle of Browser content across the overlay, so
    // those corners are squared off on the native side.
    int square_corners = 0;
};

struct AgentBrowserBounds {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool visible = false;
    // Keep the native page painted, but make it ignore pointer/keyboard input
    // while a WebUI modal dialog sits above it. Implemented as EnableWindow(FALSE)
    // on Windows and an input-ignoring surface view on macOS.
    bool interaction_blocked = false;
    std::uint64_t layout_revision = 0;
    std::vector<AgentBrowserOcclusionRect> occlusion_rects;
    // 送来这份布局的页面所在的窗口:空 = 主窗口,否则是详情面板拉出的面板窗口
    // (HWND / NSWindow*)。坐标相对那个窗口里的网页。规则见
    // agent_browser_surface_window.hpp。
    void* surface_window = nullptr;
};

struct AgentBrowserState {
    std::string page_id;
    bool supported = false;
    bool ready = false;
    bool loading = false;
    bool visible = false;
    bool active = false;
    bool closed = false;
    bool can_go_back = false;
    bool can_go_forward = false;
    bool shared_with_agent = false;
    // 页面归属的会话;空 = 旧协议或未绑定。`agent_target` 表示这一页是该会话
    // 工具省略 page_id 时的默认目标(每个会话至多一页为 true)。
    AgentBrowserPageOwner owner;
    bool agent_target = false;
    // 后台页(网页搜索静默读 360 用):不进会话页签、不当默认目标、从不显示。
    bool background = false;
    bool element_selection_active = false;
    std::uint64_t element_selection_serial = 0;
    std::string url = "about:blank";
    std::string title = kAgentBrowserDefaultTitle;
    std::string favicon;
    std::string content_state = kAgentBrowserContentStateEmpty;
    std::string failure_kind;
    std::string error;
    // Optional native diagnostics for the current failure. macOS populates
    // this with bounded NSError details; other platforms leave it empty.
    std::string diagnostic;
    // Transient event payload. It is populated only on the state snapshot that
    // completes a user element pick and is not retained in the page state.
    std::string selected_element_json;
    std::string page_annotations_json;
};

// cookie 存储相关的异步结果(切档、清除浏览数据、删除会话存储)。清除 / 删除是
// WebView2 / WebKit 的异步操作,同步 bridge 只能返回「已开始」,结果经它回推前端。
struct AgentBrowserStorageEvent {
    // "cookie_mode_changed" | "browsing_data_cleared" | "session_store_deleted"
    std::string type;
    bool ok = true;
    std::string cookie_mode;  // 事件发生时的档位名
    std::string store;        // 存储键:shared / until_quit / session:<id>
    std::string page_id;      // 由某一页触发时(清除浏览数据)
    std::string error;
};

// Native browser pages hosted in a dedicated child HWND above the ACECode main
// WebView. Each page owns its own controller/history while all pages share one
// isolated WebView2 environment. Pages use the WebView2 Profile chosen by the
// cookie storage mode (agent_browser_cookie_jars.hpp): the default Profile for
// shared, one InPrivate Profile for until_quit, one Profile per root session.
// It intentionally exposes no host objects or web-message bridge to pages.
// The daemon-side agent reaches this exact page through the authenticated
// Desktop proxy published by agent_browser_runtime; no external CDP port is
// exposed.
class AgentBrowserHost {
public:
    using StateHandler = std::function<void(const AgentBrowserState&)>;
    using DispatchHandler = std::function<void(std::function<void()>)>;
    using StorageEventHandler = std::function<void(const AgentBrowserStorageEvent&)>;

    AgentBrowserHost(void* parent_window,
                     std::int64_t desktop_pid,
                     std::string desktop_instance_id,
                     StateHandler state_handler = {},
                     DispatchHandler dispatch_handler = {},
                     std::string acecode_dir = {});
    ~AgentBrowserHost();

    AgentBrowserHost(const AgentBrowserHost&) = delete;
    AgentBrowserHost& operator=(const AgentBrowserHost&) = delete;

    bool supported() const;
    AgentBrowserState state(const std::string& page_id = {}) const;
    // 非空 owner_session_id 只返回该会话拥有的页面(Web UI 切会话时对账用)。
    std::vector<AgentBrowserState> states(
        const std::string& owner_session_id = {}) const;
    // 当前显示页(Web UI 详情栏里的那一页)。它不再是工具的默认目标,见
    // AgentBrowserPageDirectory。
    std::string active_page_id() const;

    // UI 自建页:带 owner 时页面归属该会话,但不成为该会话的 Agent 默认目标。
    std::string create_page(std::string* error = nullptr,
                            const AgentBrowserPageOwner& owner = {});
    bool close_page(const std::string& page_id, std::string* error = nullptr);
    bool select_page(const std::string& page_id, std::string* error = nullptr);
    bool set_bounds(const std::string& page_id,
                    const AgentBrowserBounds& bounds,
                    std::string* error = nullptr);
    bool navigate(const std::string& page_id,
                  const std::string& input,
                  std::string* error = nullptr);
    bool go_back(const std::string& page_id, std::string* error = nullptr);
    bool go_forward(const std::string& page_id, std::string* error = nullptr);
    bool reload(const std::string& page_id, std::string* error = nullptr);
    bool focus(const std::string& page_id, std::string* error = nullptr);
    bool set_shared_with_agent(const std::string& page_id,
                               bool shared,
                               std::string* error = nullptr);
    bool toggle_element_selection(const std::string& page_id,
                                  std::string* error = nullptr);
    void annotation_command(const std::string& page_id,
                            const std::string& command_json,
                            std::function<void(std::string)> completion);
    std::string console_logs(const std::string& page_id,
                             std::string* error = nullptr) const;
    bool open_developer_tools(const std::string& page_id,
                              std::string* error = nullptr);
    // 主窗口隐藏到托盘 / 最小化。原生视图挂在面板窗口里时不受影响。
    void set_parent_visible(bool visible);
    void refresh_layout();
    // caller:发起隐藏的页面所在的窗口(空 = 主窗口);原生视图不挂在它上面时忽略。
    void hide(const std::string& page_id = {}, void* caller = nullptr);
    // 面板窗口(或它的渲染进程)要没了:原生视图挂在它上面时搬回主窗口并隐藏。
    // 面板窗口销毁之前调用。
    void release_surface_window(void* window);

    // 「保留 Cookie」档位:"until_quit" / "shared" / "per_session"(没选过 = shared)。
    std::string cookie_mode() const;
    // 切换档位并持久化;存储变了的已打开页面按原 page id 与 URL 在新存储里重建。
    // 切到 until_quit 会清空已保存的 cookie。未知档位名返回 false。
    bool set_cookie_mode(const std::string& mode, std::string* error = nullptr);
    // 清除该页面当前所用存储的全部网站数据(异步,结果经存储事件回报)。
    bool clear_browsing_data(const std::string& page_id,
                             std::string* error = nullptr);
    // 处理状态文件里待删除的会话存储(daemon 永久删除会话后经代理提醒)。
    void process_store_tasks();
    void set_storage_event_handler(StorageEventHandler handler);

private:
    // 原生视图搬到 target 窗口(空 = 主窗口):先在原窗口藏起全部页面,由随后的布局
    // 重新摆放。
    void move_surface(void* target);

    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace acecode::desktop
