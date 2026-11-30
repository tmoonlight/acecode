#pragma once

// 联网搜索 backend 共用的 HTML 文本处理工具。故意做得很轻 — 不引入 gumbo /
// libxml2 / lexbor 等 HTML parser 依赖,只覆盖 DDG / Bing CN 的固定 ASCII
// 标签结构所需的最小集。
//
// 设计取舍见 openspec/changes/add-web-search-tool/design.md Decision 2。

#include <cstddef>
#include <string>
#include <string_view>

namespace acecode::web_search {

// 解码 HTML 实体:`&amp;` `&lt;` `&gt;` `&quot;` `&apos;` `&nbsp;` 与十进制
// `&#NN;` / 十六进制 `&#xNN;` 数字字符引用。未识别的实体原样保留。
//
// 示例:
//   "Rust &amp; Go: &quot;async&quot;"        -> "Rust & Go: \"async\""
//   "C&#43;&#43;"                              -> "C++"
//   "&#x4E2D;&#x6587;"                         -> "中文"(UTF-8 编码)
std::string html_decode_entities(std::string_view in);

// 折叠任意空白(包括换行 / tab / 多重空格)为单个空格,并 trim 首尾。
// 用于把多行 snippet 收成一行,以保持工具结果文本不超长。
std::string collapse_whitespace(std::string_view in);

// 截断到指定 Unicode-codepoint 上限。超长时附加 "…"(U+2026,UTF-8 三字节)。
// 不在 UTF-8 多字节序列中间切。
std::string truncate_with_ellipsis(std::string_view in, std::size_t max_codepoints);

// 网络层错误原文 → 固定说法(代理要求登录 / 代理拒绝连接 + 状态码 / DNS / 超时 / 连接失败 /
// TLS);认不出返回空。原文可能带内部诊断,不进给模型看的文本。
std::string network_failure_note(std::string_view error_message);

// 响应头 Server 与 Via 拼成一行诊断文本(最多 120 个字符);都没有时为空。
std::string server_note(std::string_view server, std::string_view via);

// 页面 <title> 的纯文本(解码实体、折叠空白、最多 80 个字符);没有为空。
std::string html_title(std::string_view html);

// 搜索来源拿到意外响应时的诊断片段:状态码、大小、页面标题、Server / Via。
// 只给这几项,不含正文。用于工具失败文本与日志 —— 内网排查只能拍照或发日志,
// 要一眼看出是公司网关拦截(标题 / Server 里有网关名)还是目标站点自己的页面。
std::string describe_http_page(long status_code, std::string_view body, std::string_view server);

// Used for result identity only. Display the original URL.
std::string normalize_url_for_dedup(std::string url);

} // namespace acecode::web_search
