#pragma once

// Linux 桌面壳用哪种网页内核(纯逻辑,无平台依赖,单测见
// tests/desktop/linux_web_engine_policy_test.cpp)。
//
// 默认优先用系统里已安装的 Chromium 系浏览器,没有合适的才用 WebKitGTK。
// 全文 docs/desktop-shell/linux-chromium.md。

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>

namespace acecode::desktop {

enum class LinuxWebEngine {
    Auto,       // 有合适的 Chromium 就用,否则 WebKitGTK
    Chromium,   // 同 Auto,只是用户明确选了它(失败时照样退回,不让程序打不开)
    WebKitGtk,  // 不找 Chromium
};

// config.json 的 desktop.linux_web_engine;不认识的值按 auto。
LinuxWebEngine parse_linux_web_engine(const std::string& value);

// 环境变量 ACECODE_LINUX_WEB_ENGINE 有值时盖过配置,排障用。
LinuxWebEngine effective_linux_web_engine(const std::string& configured,
                                          const std::string& environment);

// 前端用的 Tailwind v4 需要 Chromium 111;更旧的内核不认 @layer,整套样式不生效
// (Deepin 20 自带浏览器是 93)。
inline constexpr int kMinimumChromiumVersion = 111;

// 要启动浏览器才知道它的内核版本,约一秒。太旧的记在 state.json 里,可执行文件没变就
// 不再试,免得这类系统每次启动都白等。
struct ChromiumExecutable {
    std::string path;
    std::int64_t size = 0;
    std::int64_t modified_at = 0;
};

inline constexpr const char* kChromiumTooOldStateKey = "linux_chromium_too_old";

bool is_known_too_old_chromium(const nlohmann::json& state,
                               const ChromiumExecutable& executable);

void remember_too_old_chromium(nlohmann::json& state,
                               const ChromiumExecutable& executable,
                               const std::string& version);

} // namespace acecode::desktop
