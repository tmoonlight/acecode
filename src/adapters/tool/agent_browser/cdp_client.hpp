#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace acecode::agent_browser {

struct AgentBrowserElementRef {
    int index = 0;
};

std::optional<AgentBrowserElementRef> parse_agent_browser_element_ref(
    const std::string& value);

// create_page 的 background:macOS 桌面版不认,会把它当普通页显示出来,调用方在那里跳过
// 「后台读」这一步。
#ifdef __APPLE__
inline constexpr bool kAgentBrowserBackgroundPages = false;
#else
inline constexpr bool kAgentBrowserBackgroundPages = true;
#endif

// 要不要给模型看 browser_* 工具。Windows / macOS 恒为真(没开桌面壳时工具自己提示去打开);
// Linux 只有桌面壳用 Chromium 显示界面时才有内嵌浏览器,其余情况这组工具用不了。
bool agent_browser_desktop_available(const std::string& acecode_dir = {});

class AgentBrowserCdpClient {
public:
    explicit AgentBrowserCdpClient(std::string acecode_dir = {});
    ~AgentBrowserCdpClient();

    AgentBrowserCdpClient(const AgentBrowserCdpClient&) = delete;
    AgentBrowserCdpClient& operator=(const AgentBrowserCdpClient&) = delete;

    bool connect(std::chrono::milliseconds timeout,
                 const std::atomic<bool>* abort_flag,
                 std::string& error);
    void close();
    bool connected() const;
    const std::string& page_id() const;

    // 调用方会话身份(见 agent_browser_owner_from_context)。设置后每个代理请求
    // 都带 `owner`,Desktop 据此把新页归到该会话、并按会话解析默认目标页。
    // 非对象输入视为未绑定(旧式请求)。
    void set_owner(nlohmann::json owner);
    const nlohmann::json& owner() const;

    // background = true:后台页,不进会话页签、不当默认目标、从不显示(旧版 Desktop
    // 忽略这个参数,照常建成普通页)。
    bool create_page(std::chrono::milliseconds timeout,
                     const std::atomic<bool>* abort_flag,
                     std::string& error,
                     bool background = false);
    bool claim_page(std::chrono::milliseconds timeout,
                    const std::atomic<bool>* abort_flag,
                    std::string& error);
    bool select_page(const std::string& page_id,
                     std::chrono::milliseconds timeout,
                     const std::atomic<bool>* abort_flag,
                     std::string& error);
    bool close_page(std::chrono::milliseconds timeout,
                    const std::atomic<bool>* abort_flag,
                    std::string& error);
    // 提醒 Desktop 处理状态文件里的 cookie 存储待办(永久删除会话后的存储删除)。
    // 不带数据;旧版 Desktop 不认识这个操作时返回 false 与它的报错。
    bool drain_store_tasks(std::chrono::milliseconds timeout,
                           const std::atomic<bool>* abort_flag,
                           std::string& error);

    nlohmann::json command(
        const std::string& method,
        const nlohmann::json& params,
        std::chrono::milliseconds timeout,
        const std::atomic<bool>* abort_flag,
        std::string& error);

private:
    nlohmann::json request(
        const std::string& operation,
        const std::string& method,
        const nlohmann::json& params,
        std::chrono::milliseconds timeout,
        const std::atomic<bool>* abort_flag,
        std::string& error);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 代理请求报文的唯一构造点。timeout_ms 钳制到 [100, 120000];owner 只在是对象时
// 写入。抽成纯函数是为了让 owner 透传可以离线单测。
nlohmann::json build_agent_browser_proxy_request(
    const std::string& auth_token,
    const std::string& operation,
    const std::string& page_id,
    const std::string& method,
    const nlohmann::json& params,
    std::int64_t timeout_ms,
    const nlohmann::json& owner);

std::optional<std::vector<unsigned char>> decode_agent_browser_base64(
    const std::string& input);

std::optional<std::pair<std::uint32_t, std::uint32_t>>
agent_browser_png_dimensions(const std::vector<unsigned char>& bytes);

} // namespace acecode::agent_browser
