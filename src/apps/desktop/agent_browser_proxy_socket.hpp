#pragma once

// 内嵌浏览器代理的本地套接字服务端(Linux 用):daemon 里的 browser_* 工具从这里进来。
//
// 一次连接一个请求:4 字节长度 + JSON,回应同样格式,最后等对方一个字节的确认。只接受当前
// 用户的进程,文件权限 0600;令牌由上层核对。

#include "utils/joining_thread.hpp"

#include <atomic>
#include <functional>
#include <string>

#include <nlohmann/json.hpp>

namespace acecode::desktop {

class AgentBrowserProxySocket {
public:
    // 在服务线程上调用,可以阻塞;stopping() 变为 true 后应尽快返回。
    using RequestHandler = std::function<nlohmann::json(const nlohmann::json& request)>;

    AgentBrowserProxySocket() = default;
    ~AgentBrowserProxySocket();

    AgentBrowserProxySocket(const AgentBrowserProxySocket&) = delete;
    AgentBrowserProxySocket& operator=(const AgentBrowserProxySocket&) = delete;

    // 返回错误说明,空串表示已经在监听。
    std::string start(const std::string& path, RequestHandler handler);
    void stop();
    const std::atomic<bool>& stopping() const { return stopping_; }

private:
    void serve();
    void handle_connection(int connection);

    std::string path_;
    RequestHandler handler_;
    int listener_ = -1;
    std::atomic<bool> stopping_{false};
    JoiningThread thread_;
};

} // namespace acecode::desktop
