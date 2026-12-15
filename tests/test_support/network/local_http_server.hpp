#pragma once

#include "utils/joining_thread.hpp"

#include <httplib.h>

#include <chrono>
#include <functional>
#include <string>
#include <thread>

namespace acecode::test {

// 只监听 127.0.0.1 的本机假服务,用来在不发真实请求的前提下检查 provider
// 实际发出的报文。析构时先停监听再回收线程。
class LocalHttpServer {
public:
    explicit LocalHttpServer(const std::function<void(httplib::Server&)>& setup) {
        setup(server_);
        port_ = server_.bind_to_any_port("127.0.0.1");
        // The host stops and joins its listener before server_ is destroyed.
        listener_ = JoiningThread([this] { server_.listen_after_bind(); });
        for (int i = 0; i < 100 && !server_.is_running(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    ~LocalHttpServer() {
        server_.stop();
        listener_.join();
    }
    std::string url(const std::string& suffix = "/v1") const {
        return "http://127.0.0.1:" + std::to_string(port_) + suffix;
    }

private:
    httplib::Server server_;
    int port_ = 0;
    JoiningThread listener_;
};

} // namespace acecode::test
