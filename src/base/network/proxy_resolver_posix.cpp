// Linux 等其它 POSIX 平台的 auto_detect 实现:只读环境变量。Windows 走
// proxy_resolver_win.cpp,macOS 走 proxy_resolver_mac.cpp(环境变量 → 系统设置);
// 三个文件靠预处理条件互斥。
//
// libcurl 自身已经会读 env,但我们仍然显式解析后写进 ProxyOptions —— 这样:
//   (1) `/proxy` 命令能报告"当前生效代理来自哪个变量",
//   (2) 启动横幅能给用户立即可见的反馈,
//   (3) 跨平台调用方代码完全一致(各平台都走同一个 effective() 流程)。

#if !defined(_WIN32) && !defined(__APPLE__)

#include "proxy_resolver.hpp"

#include <cctype>
#include <string>

namespace acecode::network {

namespace {

// 从 URL 抽 scheme(仅供本文件内部用,头文件没暴露这个 helper)。
std::string scheme_of_url(const std::string& url) {
    auto pos = url.find("://");
    if (pos == std::string::npos) return "https";
    std::string s = url.substr(0, pos);
    for (auto& c : s) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // anonymous namespace

ResolvedProxy auto_detect(const NetworkConfig& /*cfg*/, const std::string& target_url) {
    if (auto env = proxy_from_environment(scheme_of_url(target_url))) return *env;
    return {"", "none"};
}

// 这些平台的 auto 只读环境变量,结果里不会有 pac 字段,也没有系统设置可以监听。
std::optional<ResolvedProxy> evaluate_system_pac(bool /*auto_detect*/,
                                                 const std::string& /*pac_url*/,
                                                 const std::string& /*target_url*/) {
    return std::nullopt;
}

void reset_system_pac_state() {}

bool consume_system_proxy_change() { return false; }

} // namespace acecode::network

#endif // !_WIN32 && !__APPLE__
