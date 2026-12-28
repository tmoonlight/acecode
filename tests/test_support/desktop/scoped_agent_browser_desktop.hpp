#pragma once

#include "ipc/agent_browser_runtime.hpp"

#include <cstdlib>
#include <string>

namespace acecode::test_support {

// 假装桌面壳的内嵌浏览器可用 / 不可用。只有 Linux 看这个环境变量,别的平台上什么都不做。
class ScopedAgentBrowserDesktop {
public:
    explicit ScopedAgentBrowserDesktop(bool available = true) {
#ifdef __linux__
        if (const char* value = std::getenv(desktop::kAgentBrowserDesktopEnvironment)) {
            previous_ = value;
            had_value_ = true;
        }
        if (available) {
            ::setenv(desktop::kAgentBrowserDesktopEnvironment, "1", 1);
        } else {
            ::unsetenv(desktop::kAgentBrowserDesktopEnvironment);
        }
#else
        (void)available;
#endif
    }
    ~ScopedAgentBrowserDesktop() {
#ifdef __linux__
        if (had_value_) {
            ::setenv(desktop::kAgentBrowserDesktopEnvironment, previous_.c_str(), 1);
        } else {
            ::unsetenv(desktop::kAgentBrowserDesktopEnvironment);
        }
#endif
    }

    ScopedAgentBrowserDesktop(const ScopedAgentBrowserDesktop&) = delete;
    ScopedAgentBrowserDesktop& operator=(const ScopedAgentBrowserDesktop&) = delete;

private:
    std::string previous_;
    bool had_value_ = false;
};

} // namespace acecode::test_support
