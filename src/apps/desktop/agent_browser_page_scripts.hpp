#pragma once

// 内嵌浏览器在网页里执行的脚本,以及对结果的校验和整理。Windows(WebView2)与 Linux
// (Chromium)共用:两边都用 DevTools 协议的 Runtime.evaluate 执行。

#include <cstddef>
#include <string>

#include <nlohmann/json.hpp>

namespace acecode::desktop::agent_browser_common {

inline constexpr std::size_t kAgentBrowserMaxConsoleEntries = 1000;
inline constexpr std::size_t kAgentBrowserMaxConsoleEntryBytes = 16 * 1024;
inline constexpr std::size_t kAgentBrowserMaxFaviconBytes = 256 * 1024;
inline constexpr char kAgentBrowserElementPickerKey[] =
    "__acecodeAgentBrowserElementPickerV1";

bool valid_agent_browser_favicon(const std::string& value);
const char* agent_browser_favicon_expression();
std::string clip_agent_browser_text(std::string value,
                                    std::size_t max_bytes);
std::string cdp_remote_object_text(const nlohmann::json& object);
const char* agent_browser_element_picker_expression();
// Runtime.evaluate 的整个回应 -> 用户选中的元素;取消或格式不对时为 null。
nlohmann::json agent_browser_selected_element(const nlohmann::json& response);

} // namespace acecode::desktop::agent_browser_common
