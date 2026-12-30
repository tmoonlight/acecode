// WebServer::local_request:进程内调用一次自己的 HTTP 接口,不经过网络。
//
// 给手机连接模块(src/apps/daemon/mobile)用:手机输入框要和电脑的一致,发消息、换模型、
// 执行斜杠命令、列文件就走网页用的同一批接口,规则只有一份。调用方负责先核对授权,
// 并且自己拼请求,不能把手机发来的路径或参数原样转进来。

#include "server_impl.hpp"

#include "utils/url_encoding.hpp"

#include <chrono>

namespace acecode::web {
using nlohmann::json;

LocalReply WebServer::local_request(const std::string& method, const std::string& path,
                                    const std::vector<std::pair<std::string, std::string>>& query,
                                    const json& body) {
    LocalReply reply;
    if (!impl_ || impl_->shutdown_requested.load()) return reply;
    // 路由表在 run() 里才定型,手机可能比它先连上。
    if (impl_->app.wait_for_server_start(std::chrono::seconds(5)) != std::cv_status::no_timeout) return reply;
    std::string url = path;
    char separator = '?';
    for (const auto& [key, value] : query) {
        url += separator + key + '=' + utils::percent_encode_query_component(value);
        separator = '&';
    }
    crow::request request;
    request.method = method_from_string(method.c_str());
    request.raw_url = url;
    request.url = path;
    request.url_params = crow::query_string(url);
    request.remote_ip_address = "127.0.0.1";
    request.add_header("Host", "127.0.0.1");
    if (!impl_->deps.token.empty()) request.add_header("X-ACECode-Token", impl_->deps.token);
    if (!body.is_null()) {
        request.add_header("Content-Type", "application/json");
        request.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    crow::response response;
    impl_->app.handle_full(request, response);
    reply.status = response.code;
    reply.body = json::parse(response.body, nullptr, false);
    return reply;
}

} // namespace acecode::web
