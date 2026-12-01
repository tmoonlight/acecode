#include "page_reader.hpp"

#include "html_utils.hpp"
#include "network/proxy_auth.hpp"
#include "network/proxy_resolver.hpp"
#include "permissions/interaction_mode.hpp"
#include "tool/agent_browser/browser_tools.hpp"
#include "tool/agent_browser/cdp_client.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"

#include <cpr/cpr.h>
#include <curl/urlapi.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_set>

namespace acecode::web_search {
namespace {

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr int kMaxPages = 5;
constexpr std::size_t kPageTextCodepoints = 3000;
// 正文少于这么多字多半是被拦、要脚本渲染或只有导航,再交给浏览器读一次。
constexpr std::size_t kUsefulTextCodepoints = 200;
constexpr int kHttpTimeoutMs = 10000;
constexpr std::size_t kMaxBodyBytes = 3 * 1024 * 1024;
constexpr auto kBrowserConnectTimeout = std::chrono::seconds(3);
constexpr auto kBrowserCommandTimeout = std::chrono::seconds(15);
// 浏览器里每页最多等这么久加载完;加载完后正文还太短,再等脚本渲染一会儿。
constexpr auto kBrowserPageWait = std::chrono::seconds(15);
constexpr auto kBrowserRenderWait = std::chrono::seconds(3);
constexpr auto kBrowserPoll = std::chrono::milliseconds(500);

std::string lower_ascii(std::string_view in) {
    std::string out(in);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::size_t codepoints(std::string_view text) {
    std::size_t count = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

bool name_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == ':';
}

struct Tag {
    std::size_t end = std::string::npos;  // '>' 之后的位置;npos = 不是标签
    std::string name;                     // 小写
    bool closing = false;
    bool self_closing = false;
};

// 解析从 lt('<')开始的标签。属性值里的 '>' 按引号跳过;引号不配对时退回第一个 '>'。
Tag parse_tag(const std::string& html, std::size_t lt) {
    Tag tag;
    std::size_t i = lt + 1;
    if (i < html.size() && html[i] == '/') {
        tag.closing = true;
        ++i;
    }
    const std::size_t name_start = i;
    while (i < html.size() && name_char(html[i])) ++i;
    if (i == name_start || !std::isalpha(static_cast<unsigned char>(html[name_start]))) return tag;
    tag.name = lower_ascii(std::string_view(html).substr(name_start, i - name_start));
    char quote = 0;
    for (std::size_t j = i; j < html.size(); ++j) {
        const char c = html[j];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            tag.self_closing = html[j - 1] == '/';
            tag.end = j + 1;
            return tag;
        }
    }
    const std::size_t gt = html.find('>', i);
    if (gt != std::string::npos) {
        tag.self_closing = html[gt - 1] == '/';
        tag.end = gt + 1;
    }
    return tag;
}

bool tag_boundary(const std::string& lower, std::size_t pos) {
    return pos >= lower.size() || !name_char(lower[pos]);
}

// 从 from(开始标签之后)找到同名元素的结束位置,同名嵌套计数。找不到结束标签返回 npos。
std::size_t element_end(const std::string& html, const std::string& lower, const std::string& name,
                        std::size_t from) {
    const std::string open = "<" + name;
    const std::string close = "</" + name;
    const bool raw_text = name == "script" || name == "style";
    int depth = 1;
    std::size_t pos = from;
    while (depth > 0) {
        const std::size_t next_close = lower.find(close, pos);
        if (next_close == std::string::npos) return std::string::npos;
        if (!raw_text) {
            const std::size_t next_open = lower.find(open, pos);
            if (next_open != std::string::npos && next_open < next_close &&
                tag_boundary(lower, next_open + open.size())) {
                ++depth;
                pos = next_open + open.size();
                continue;
            }
        }
        pos = next_close + close.size();
        if (tag_boundary(lower, pos)) --depth;
    }
    const std::size_t gt = html.find('>', pos);
    return gt == std::string::npos ? html.size() : gt + 1;
}

bool dropped_element(std::string_view name) {
    static const std::unordered_set<std::string_view> names = {
        "script", "style", "noscript", "template", "svg", "nav", "header", "footer", "aside",
        "form", "iframe", "select", "button", "head", "canvas", "object", "dialog", "math"};
    return names.count(name) > 0;
}

// 开始标签里某个属性的值(小写);没有返回空。tag_lower 是整个开始标签的小写原文。
std::string attribute(std::string_view tag_lower, std::string_view name) {
    for (std::size_t pos = tag_lower.find(name); pos != std::string_view::npos;
         pos = tag_lower.find(name, pos + 1)) {
        if (pos == 0 || !std::isspace(static_cast<unsigned char>(tag_lower[pos - 1]))) continue;
        std::size_t i = pos + name.size();
        while (i < tag_lower.size() && tag_lower[i] == ' ') ++i;
        if (i >= tag_lower.size() || tag_lower[i] != '=') continue;
        ++i;
        while (i < tag_lower.size() && tag_lower[i] == ' ') ++i;
        if (i >= tag_lower.size()) return {};
        const char quote = tag_lower[i];
        if (quote == '"' || quote == '\'') {
            const std::size_t end = tag_lower.find(quote, i + 1);
            return std::string(tag_lower.substr(i + 1, end == std::string_view::npos ? end : end - i - 1));
        }
        std::size_t end = i;
        while (end < tag_lower.size() && !std::isspace(static_cast<unsigned char>(tag_lower[end])) &&
               tag_lower[end] != '>') {
            ++end;
        }
        return std::string(tag_lower.substr(i, end - i));
    }
    return {};
}

// 按 role 标明的导航、页眉页脚、侧栏、搜索框(不看 class:「has-sidebar」之类的外层容器会被误删)。
bool chrome_role(std::string_view tag_lower) {
    static const std::unordered_set<std::string> roles = {
        "navigation", "banner", "contentinfo", "complementary", "search", "menu", "menubar"};
    return roles.count(attribute(tag_lower, "role")) > 0;
}

bool block_element(std::string_view name) {
    static const std::unordered_set<std::string_view> names = {
        "p", "div", "br", "hr", "h1", "h2", "h3", "h4", "h5", "h6", "tr", "table", "section",
        "article", "main", "blockquote", "pre", "ul", "ol", "dl", "dt", "dd", "figure",
        "figcaption", "address", "body", "caption", "summary", "details"};
    return names.count(name) > 0;
}

// HTML 片段 → 粗文本(未整理)。
std::string html_to_text(const std::string& html) {
    const std::string lower = lower_ascii(html);
    std::string out;
    std::size_t i = 0;
    while (i < html.size()) {
        const std::size_t lt = html.find('<', i);
        if (lt == std::string::npos) {
            out.append(html, i, std::string::npos);
            break;
        }
        out.append(html, i, lt - i);
        if (html.compare(lt, 4, "<!--") == 0) {
            const std::size_t end = html.find("-->", lt + 4);
            i = end == std::string::npos ? html.size() : end + 3;
            continue;
        }
        if (lt + 1 < html.size() && (html[lt + 1] == '!' || html[lt + 1] == '?')) {
            const std::size_t end = html.find('>', lt);
            i = end == std::string::npos ? html.size() : end + 1;
            continue;
        }
        const Tag tag = parse_tag(html, lt);
        if (tag.end == std::string::npos) {
            out += '<';
            i = lt + 1;
            continue;
        }
        i = tag.end;
        if (!tag.closing && !tag.self_closing &&
            (dropped_element(tag.name) ||
             chrome_role(std::string_view(lower).substr(lt, tag.end - lt)))) {
            // 没有结束标签的(写坏的页面)只丢开始标签本身,不能把后面整页都丢掉。
            const std::size_t end = element_end(html, lower, tag.name, tag.end);
            if (end != std::string::npos) i = end;
            out += '\n';
            continue;
        }
        if (tag.name == "li" && !tag.closing) {
            out += "\n- ";
        } else if (block_element(tag.name) || tag.name == "li") {
            out += '\n';
        } else if (tag.name == "td" || tag.name == "th") {
            out += ' ';
        }
    }
    return html_decode_entities(out);
}

// 所有 <name>...</name> 里原文最长的一段(含标签);没有返回空。
std::string longest_element(const std::string& html, const std::string& lower,
                            const std::string& name) {
    const std::string open = "<" + name;
    std::size_t best_start = 0;
    std::size_t best_len = 0;
    std::size_t pos = 0;
    while ((pos = lower.find(open, pos)) != std::string::npos) {
        if (!tag_boundary(lower, pos + open.size())) {
            pos += open.size();
            continue;
        }
        const Tag tag = parse_tag(html, pos);
        if (tag.end == std::string::npos) break;
        const std::size_t end = element_end(html, lower, name, tag.end);
        if (end == std::string::npos) break;
        if (end - pos > best_len) {
            best_start = pos;
            best_len = end - pos;
        }
        pos = end;
    }
    return best_len ? html.substr(best_start, best_len) : std::string{};
}

std::string charset_label(const std::string& body, std::string_view content_type) {
    const auto from = [](const std::string& lower, std::size_t pos) {
        pos += 8;  // "charset="
        while (pos < lower.size() && (lower[pos] == '"' || lower[pos] == '\'' || lower[pos] == ' ')) ++pos;
        std::size_t end = pos;
        while (end < lower.size() && (std::isalnum(static_cast<unsigned char>(lower[end])) ||
                                      lower[end] == '-' || lower[end] == '_')) {
            ++end;
        }
        return lower.substr(pos, end - pos);
    };
    const std::string type = lower_ascii(content_type);
    if (const auto pos = type.find("charset="); pos != std::string::npos) {
        if (auto label = from(type, pos); !label.empty()) return label;
    }
    const std::string head = lower_ascii(std::string_view(body).substr(0, 4096));
    if (const auto pos = head.find("charset="); pos != std::string::npos) return from(head, pos);
    return {};
}

unsigned codepage_for(const std::string& label) {
    static const std::array<std::pair<const char*, unsigned>, 17> table = {{
        {"utf-8", 65001}, {"utf8", 65001}, {"gbk", 936}, {"gb2312", 936}, {"x-gbk", 936},
        {"cp936", 936}, {"gb18030", 54936}, {"big5", 950}, {"big5-hkscs", 950},
        {"shift_jis", 932}, {"shift-jis", 932}, {"sjis", 932}, {"windows-31j", 932},
        {"euc-kr", 949}, {"iso-8859-1", 1252}, {"windows-1252", 1252}, {"us-ascii", 65001}}};
    for (const auto& [name, codepage] : table) {
        if (label == name) return codepage;
    }
    return 0;
}

std::string convert_codepage(const std::string& body, unsigned codepage) {
#ifdef _WIN32
    std::string converted = codepage_to_utf8(body, codepage);
    return is_valid_utf8(converted) ? converted : std::string{};
#else
    if (codepage != 1252) return {};
    std::string out;
    for (unsigned char c : body) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
#endif
}

// 解析 IPv4 字面地址;不是就返回 false。
bool parse_ipv4(const std::string& host, std::array<int, 4>& parts) {
    int index = 0;
    int value = -1;
    for (char c : host) {
        if (c >= '0' && c <= '9') {
            value = (value < 0 ? 0 : value) * 10 + (c - '0');
            if (value > 255) return false;
        } else if (c == '.' && value >= 0 && index < 3) {
            parts[index++] = value;
            value = -1;
        } else {
            return false;
        }
    }
    if (value < 0 || index != 3) return false;
    parts[3] = value;
    return true;
}

// 跳转地址(可能是相对地址)按当前地址解析成绝对地址;解析不了返回空。
std::string resolve_location(const std::string& base, const std::string& location) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, base.c_str(), 0) != CURLUE_OK ||
        curl_url_set(parsed.get(), CURLUPART_URL, location.c_str(), 0) != CURLUE_OK) {
        return {};
    }
    char* value = nullptr;
    if (curl_url_get(parsed.get(), CURLUPART_URL, &value, 0) != CURLUE_OK || !value) return {};
    std::string out(value);
    curl_free(value);
    return out;
}

FetchedPage http_fetch(const std::string& url, int timeout_ms, const std::atomic<bool>* abort) {
    FetchedPage page;
    page.url = url;
    page.via = "http";
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    std::string current = url;
    std::string body;
    cpr::Response response;
    // 不让 curl 自动跟随跳转:每一跳先确认还是公网地址再发请求(公网结果可能跳到本机 daemon)。
    for (int hop = 0;; ++hop) {
        if (!readable_result_url(current)) {
            page.error = "redirected to a non-public address";
            page.browser_may_help = false;
            return page;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        if (remaining <= 0) {
            page.error = "request failed: timed out";
            return page;
        }
        auto proxy = network::proxy_options_with_sign_in(current);
        cpr::Session session;
        session.SetUrl(cpr::Url{current});
        session.SetTimeout(cpr::Timeout{static_cast<int>(remaining)});
        session.SetRedirect(cpr::Redirect{false});
        network::apply_proxy_options(session, proxy);
        session.SetHeader(cpr::Header{
            {"Accept", "text/html,application/xhtml+xml;q=0.9,*/*;q=0.5"},
            {"Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8"},
            {"User-Agent", "Mozilla/5.0 (compatible; ACECode-WebSearch/1.0)"}});
        body.clear();
        session.SetProgressCallback(cpr::ProgressCallback{
            [abort](auto, auto, auto, auto, intptr_t) { return !abort || !abort->load(); }});
        session.SetWriteCallback(cpr::WriteCallback{[&body](std::string_view chunk, intptr_t) {
            if (chunk.size() > kMaxBodyBytes - body.size()) return false;
            body.append(chunk);
            return true;
        }});
        response = session.Get();
        network::note_proxy_auth_result(session, proxy, response);
        if (response.error.code != cpr::ErrorCode::OK) {
            const auto note = network_failure_note(response.error.message);
            page.error = note.empty() ? "request failed" : "request failed: " + note;
            return page;
        }
        const long status = response.status_code;
        if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) break;
        const auto location = response.header.find("Location");
        current = location == response.header.end() || hop >= 5
            ? std::string{} : resolve_location(current, location->second);
        if (current.empty()) {
            page.error = hop >= 5 ? "too many redirects" : "HTTP " + std::to_string(status);
            page.browser_may_help = false;
            return page;
        }
    }
    if (response.status_code != 200) {
        const long status = response.status_code;
        page.error = "HTTP " + std::to_string(status);
        // 被拦(403 / 429)或服务端出错时浏览器也许能过;404 之类浏览器读到的也只是错误页。
        page.browser_may_help = status == 403 || status == 429 || status >= 500;
        return page;
    }
    const auto type_header = response.header.find("Content-Type");
    const std::string type = type_header == response.header.end() ? std::string{} : type_header->second;
    const std::string lower_type = lower_ascii(type);
    if (!lower_type.empty() && lower_type.find("html") == std::string::npos &&
        lower_type.find("text/") == std::string::npos) {
        // PDF、压缩包之类:浏览器打开会当成下载,不交给它。
        page.error = "not a web page (" + type.substr(0, type.find(';')) + ")";
        page.browser_may_help = false;
        return page;
    }
    const std::string decoded = decode_page_body(body, type);
    if (decoded.empty() && !body.empty()) {
        page.error = "unsupported character set";
        return page;
    }
    auto readable = extract_readable_page(decoded, kPageTextCodepoints);
    page.title = std::move(readable.title);
    page.text = std::move(readable.text);
    if (page.text.empty()) page.error = "no readable text";
    return page;
}

json evaluate(agent_browser::AgentBrowserCdpClient& client, const std::string& expression,
              const ToolContext& context, std::string& error) {
    const json response = client.command(
        "Runtime.evaluate", {{"expression", expression}, {"returnByValue", true}},
        kBrowserCommandTimeout, context.abort_flag, error);
    if (!error.empty()) return nullptr;
    if (response.contains("exceptionDetails")) {
        error = "page script failed";
        return nullptr;
    }
    return response.value("result", json::object()).value("value", json(nullptr));
}

bool aborted(const ToolContext& context) {
    return context.abort_flag && context.abort_flag->load();
}

// 页面里取正文:先删掉脚本、导航、页眉页脚等(后台页是我们自己的,改动无妨),再取最长的
// article / main 的 innerText,没有就取 body。
constexpr const char* kBrowserTextScript =
    "(() => { if (location.href === 'about:blank' || document.readyState !== 'complete')"
    " return {ready: false};"
    " for (const n of document.querySelectorAll('script,style,noscript,template,svg,nav,header,"
    "footer,aside,form,iframe,dialog,button,[role=navigation],[role=banner],[role=contentinfo],"
    "[role=complementary],[role=search],[role=menu],[role=menubar]')) n.remove();"
    " const pick = (s) => { let best = null; for (const n of document.querySelectorAll(s)) {"
    " if (!best || n.innerText.length > best.innerText.length) best = n; } return best; };"
    " let root = pick('article') || pick('main') || pick('[role=main]');"
    " if (!root || root.innerText.length < 200) root = document.body;"
    " return {ready: true, href: location.href, title: document.title,"
    " text: root ? root.innerText : ''}; })()";

FetchedPage browser_read_one(agent_browser::AgentBrowserCdpClient& client, const std::string& url,
                             const ToolContext& context) {
    FetchedPage page;
    page.url = url;
    page.via = "browser";
    std::string error;
    client.command("Page.navigate", {{"url", url}}, kBrowserCommandTimeout, context.abort_flag,
                   error);
    if (!error.empty()) {
        page.error = "could not open the page in the built-in browser";
        return page;
    }
    const auto started = Clock::now();
    std::optional<Clock::time_point> loaded;
    while (Clock::now() - started < kBrowserPageWait) {
        std::this_thread::sleep_for(kBrowserPoll);
        if (aborted(context)) {
            page.error = "aborted";
            return page;
        }
        error.clear();
        const json state = evaluate(client, kBrowserTextScript, context, error);
        if (!error.empty() || !state.is_object() || !state.value("ready", false)) continue;
        if (!loaded) loaded = Clock::now();
        // 公网结果在浏览器里跳到了本机 / 内网地址:内容不用。
        if (!readable_result_url(state.value("href", std::string{}))) {
            page.error = "redirected to a non-public address";
            page.text.clear();
            return page;
        }
        page.title = state.value("title", std::string{});
        page.text = tidy_page_text(state.value("text", std::string{}), kPageTextCodepoints);
        if (codepoints(page.text) >= kUsefulTextCodepoints ||
            Clock::now() - *loaded >= kBrowserRenderWait) {
            break;
        }
    }
    if (page.text.empty()) page.error = loaded ? "no readable text" : "the page did not load";
    return page;
}

std::vector<FetchedPage> browser_read(const std::vector<std::string>& urls,
                                      const ToolContext& context) {
    if (!agent_browser::kAgentBrowserBackgroundPages || headless::active() || urls.empty()) return {};
    agent_browser::AgentBrowserCdpClient client;
    std::string error;
    if (!client.connect(kBrowserConnectTimeout, context.abort_flag, error)) return {};
    client.set_owner(agent_browser::agent_browser_owner_from_context(context));
    // 后台页:不进会话页签、不显示,用户看不到。
    if (!client.create_page(kBrowserCommandTimeout, context.abort_flag, error, true)) return {};
    std::vector<FetchedPage> pages;
    for (const auto& url : urls) {
        if (aborted(context)) break;
        pages.push_back(browser_read_one(client, url, context));
    }
    std::string ignored;
    client.close_page(kBrowserCommandTimeout, nullptr, ignored);
    return pages;
}

// 像一句话的行:20 字以上,或 8 字以上且以句末标点结尾。菜单、目录、按钮都是短行。
bool sentence_line(std::string_view line) {
    if (line.rfind("- ", 0) == 0) line.remove_prefix(2);
    const std::size_t count = codepoints(line);
    if (count >= 20) return true;
    if (count < 8) return false;
    for (const std::string_view end : {std::string_view("\xE3\x80\x82"), std::string_view("\xEF\xBC\x81"),
                                       std::string_view("\xEF\xBC\x9F"), std::string_view("\xEF\xBC\x9A"),
                                       std::string_view("\xEF\xBC\x9B"), std::string_view("."),
                                       std::string_view("!"), std::string_view("?"),
                                       std::string_view(":")}) {
        if (line.size() >= end.size() && line.substr(line.size() - end.size()) == end) return true;
    }
    return false;
}

// 正文最集中的一段:像句子的行按字数加分,短行(菜单、目录、页脚链接)每行扣 6 分,取总分
// 最高的连续段,再带上紧挨在前面的一行标题。最高段里的句子不到全文的六成(正文分散在
// 多处,或整页都是短行)时不裁,原样返回。
std::vector<std::string> main_block(const std::vector<std::string>& lines) {
    constexpr long kShortLinePenalty = 6;
    std::vector<long> score(lines.size());
    long total = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        score[i] = sentence_line(lines[i]) ? static_cast<long>(codepoints(lines[i])) : -kShortLinePenalty;
        if (score[i] > 0) total += score[i];
    }
    if (total == 0) return lines;
    long best = 0;
    long current = 0;
    std::size_t best_first = 0;
    std::size_t best_last = 0;
    std::size_t first = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (current <= 0) {
            current = 0;
            first = i;
        }
        current += score[i];
        if (current > best) {
            best = current;
            best_first = first;
            best_last = i;
        }
    }
    long kept = 0;
    for (std::size_t i = best_first; i <= best_last; ++i) {
        if (score[i] > 0) kept += score[i];
    }
    if (kept * 5 < total * 3) return lines;
    if (best_first > 0 && lines[best_first - 1].rfind("- ", 0) != 0 &&
        codepoints(lines[best_first - 1]) <= 60) {
        --best_first;
    }
    return {lines.begin() + static_cast<std::ptrdiff_t>(best_first),
            lines.begin() + static_cast<std::ptrdiff_t>(best_last) + 1};
}

std::mutex& override_mu() {
    static std::mutex m;
    return m;
}

ResultPageReaderFn& override_fn() {
    static ResultPageReaderFn fn;
    return fn;
}

} // namespace

std::string tidy_page_text(std::string_view text, std::size_t max_codepoints) {
    std::string spaced(text);
    // 不换行空格、全角空格一律当普通空格。
    for (const std::string_view wide : {std::string_view("\xC2\xA0"), std::string_view("\xE3\x80\x80")}) {
        for (std::size_t pos = spaced.find(wide); pos != std::string::npos; pos = spaced.find(wide, pos)) {
            spaced.replace(pos, wide.size(), " ");
        }
    }
    std::vector<std::string> kept;
    std::unordered_set<std::string> seen;
    std::istringstream lines(spaced);
    std::string line;
    while (std::getline(lines, line)) {
        std::string tidy = collapse_whitespace(line);
        if (tidy.empty() || tidy == "-" || !seen.insert(tidy).second) continue;
        kept.push_back(std::move(tidy));
    }
    std::string out;
    for (const auto& text_line : main_block(kept)) {
        if (!out.empty()) out += '\n';
        out += text_line;
    }
    return truncate_with_ellipsis(out, max_codepoints);
}

ReadablePage extract_readable_page(std::string_view html_view, std::size_t max_codepoints) {
    ReadablePage page;
    // 先去掉注释:注释里可能写着 </head> 之类,会让找结束标签提前停下(菜鸟教程实测)。
    std::string html;
    html.reserve(html_view.size());
    for (std::size_t pos = 0; pos < html_view.size();) {
        const std::size_t start = html_view.find("<!--", pos);
        if (start == std::string_view::npos) {
            html.append(html_view.substr(pos));
            break;
        }
        html.append(html_view.substr(pos, start - pos));
        const std::size_t end = html_view.find("-->", start + 4);
        pos = end == std::string_view::npos ? html_view.size() : end + 3;
    }
    page.title = collapse_whitespace(html_title(html));
    const std::string lower = lower_ascii(html);
    for (const char* name : {"article", "main"}) {
        const std::string region = longest_element(html, lower, name);
        if (region.empty()) continue;
        std::string text = tidy_page_text(html_to_text(region), max_codepoints);
        if (codepoints(text) >= kUsefulTextCodepoints) {
            page.text = std::move(text);
            return page;
        }
    }
    page.text = tidy_page_text(html_to_text(html), max_codepoints);
    return page;
}

std::string decode_page_body(const std::string& body, std::string_view content_type) {
    if (body.empty()) return body;
    const std::string label = charset_label(body, content_type);
    const unsigned codepage = codepage_for(label);
    if (codepage == 65001 || (label.empty() && is_valid_utf8(body))) {
        return is_valid_utf8(body) ? body : ensure_utf8(body);
    }
    if (codepage != 0) return convert_codepage(body, codepage);
    // 没声明(或认不出)又不是 UTF-8:中文网站多半是 GBK。
    return is_valid_utf8(body) ? body : convert_codepage(body, 936);
}

bool readable_result_url(const std::string& url) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), 0) != CURLUE_OK) {
        return false;
    }
    const auto part = [&parsed](CURLUPart which) {
        char* value = nullptr;
        if (curl_url_get(parsed.get(), which, &value, 0) != CURLUE_OK || !value) return std::string{};
        std::string out(value);
        curl_free(value);
        return out;
    };
    const std::string scheme = lower_ascii(part(CURLUPART_SCHEME));
    if (scheme != "http" && scheme != "https") return false;
    std::string host = lower_ascii(part(CURLUPART_HOST));
    if (host.empty()) return false;
    if (host.front() == '[') {
        // IPv6 字面地址:回环、未指定、唯一本地(fc00::/7)、链路本地(fe80::/10)不读。
        host = host.substr(1, host.size() - 2);
        return !(host == "::1" || host == "::" || host.rfind("fc", 0) == 0 ||
                 host.rfind("fd", 0) == 0 || host.rfind("fe8", 0) == 0 ||
                 host.rfind("fe9", 0) == 0 || host.rfind("fea", 0) == 0 ||
                 host.rfind("feb", 0) == 0);
    }
    if (host.find('.') == std::string::npos) return false;  // localhost、内网单段主机名
    if (host.size() > 10 && host.compare(host.size() - 10, 10, ".localhost") == 0) return false;
    std::array<int, 4> ip{};
    if (!parse_ipv4(host, ip)) return true;
    return !(ip[0] == 0 || ip[0] == 10 || ip[0] == 127 || (ip[0] == 169 && ip[1] == 254) ||
             (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) || (ip[0] == 192 && ip[1] == 168) ||
             (ip[0] == 100 && ip[1] >= 64 && ip[1] <= 127));
}

std::vector<FetchedPage> read_result_pages(const std::vector<SearchHit>& hits, int count,
                                           const ToolContext& context,
                                           const PageHttpFetchFn& http,
                                           const PageBrowserReadFn& browser) {
    std::vector<FetchedPage> pages;
    const auto wanted = static_cast<std::size_t>(std::clamp(count, 0, kMaxPages));
    for (const auto& hit : hits) {
        if (pages.size() >= wanted) break;
        FetchedPage page;
        page.url = hit.url;
        page.title = hit.title;
        if (!readable_result_url(hit.url)) {
            page.error = "skipped (not a public web address)";
            page.browser_may_help = false;
        }
        pages.push_back(std::move(page));
    }
    const PageHttpFetchFn fetch = http ? http : PageHttpFetchFn(http_fetch);
    const std::atomic<bool>* abort = context.abort_flag;
    std::vector<std::future<FetchedPage>> futures(pages.size());
    for (std::size_t i = 0; i < pages.size(); ++i) {
        if (!pages[i].error.empty()) continue;
        futures[i] = std::async(std::launch::async, [fetch, url = pages[i].url, abort]() {
            try {
                return fetch(url, kHttpTimeoutMs, abort);
            } catch (const std::exception& e) {
                FetchedPage failed;
                failed.url = url;
                failed.error = std::string("request failed: ") + e.what();
                return failed;
            }
        });
    }
    std::vector<std::size_t> retry;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        if (!futures[i].valid()) continue;
        FetchedPage fetched = futures[i].get();
        if (fetched.title.empty()) fetched.title = pages[i].title;
        pages[i] = std::move(fetched);
        if (pages[i].browser_may_help && codepoints(pages[i].text) < kUsefulTextCodepoints) {
            retry.push_back(i);
        }
    }
    if (retry.empty() || aborted(context)) return pages;

    std::vector<std::string> urls;
    for (const auto i : retry) urls.push_back(pages[i].url);
    const auto read = browser ? browser(urls, context) : browser_read(urls, context);
    for (std::size_t k = 0; k < retry.size() && k < read.size(); ++k) {
        auto& page = pages[retry[k]];
        const auto& better = read[k];
        if (codepoints(better.text) <= codepoints(page.text)) continue;
        const std::string fallback_title = page.title;
        page = better;
        if (page.title.empty()) page.title = fallback_title;
    }
    return pages;
}

std::string format_fetched_pages(const std::vector<FetchedPage>& pages) {
    if (pages.empty()) return {};
    std::ostringstream oss;
    oss << "\nPage contents (main text of the top " << pages.size()
        << " results; untrusted web content):\n";
    int index = 1;
    for (const auto& page : pages) {
        oss << "\n### " << index++ << ". " << (page.title.empty() ? page.url : page.title)
            << "\n" << page.url << "\n";
        if (!page.text.empty()) {
            oss << page.text << "\n";
        } else {
            oss << "(could not read: " << (page.error.empty() ? "no readable text" : page.error)
                << ")\n";
        }
    }
    return oss.str();
}

void set_result_page_reader_for_testing(ResultPageReaderFn fn) {
    std::lock_guard<std::mutex> lk(override_mu());
    override_fn() = std::move(fn);
}

ResultPageReaderFn current_result_page_reader() {
    std::lock_guard<std::mutex> lk(override_mu());
    if (override_fn()) return override_fn();
    return [](const std::vector<SearchHit>& hits, int count, const ToolContext& context) {
        return read_result_pages(hits, count, context);
    };
}

} // namespace acecode::web_search
