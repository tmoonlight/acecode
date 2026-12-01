#include "so360_browser.hpp"

#include "domestic_backend.hpp"
#include "permissions/interaction_mode.hpp"
#include "tool/agent_browser/browser_tools.hpp"
#include "tool/question_policy.hpp"
#include "tool/agent_browser/cdp_client.hpp"
#include "utils/logger.hpp"

#include <chrono>
#include <map>
#include <optional>
#include <mutex>
#include <string_view>
#include <thread>

namespace acecode::web_search {
namespace {

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

// 没有桌面版时 connect 很快失败;有桌面版但卡住时也不能让搜索久等。
constexpr auto kConnectTimeout = std::chrono::seconds(3);
constexpr auto kCommandTimeout = std::chrono::seconds(15);
// 后台页从导航到得出结论(读到结果 / 没结果 / 被拦)最多等这么久,经代理加载可能慢。
constexpr auto kBackgroundWait = std::chrono::seconds(25);
// 加载完但认不出的页面(跳转中间页、脚本页)连续这么多次不变才算被拦,没结果也一样;
// 标题带验证字样的立即算。
constexpr int kSettledChecks = 3;
// 人机验证通常十几秒到一分钟;3 分钟没完成多半是用户没注意到,交给模型说明。
constexpr auto kHumanCheckWait = std::chrono::minutes(3);
constexpr auto kPollInterval = std::chrono::milliseconds(1000);
constexpr std::string_view kResultsTitleSuffix = "_360搜索";
// 显示给用户的页面加载完后一次都没被看到(没人在看这个会话:消息通道、定时任务、用户在
// 别的会话)就不再等。桌面版只把加载完、且所属会话正开着的页面设为可见;加载中一律是
// hidden,经代理加载可能很慢,所以从页面第一次加载完才开始数。
constexpr auto kUnseenGiveUp = std::chrono::seconds(10);
// 没人看 / 等待超时 / 页面被关之后,同一会话这么久不再弹页面:模型一个回合会连发好几次
// 搜索,不能每次都再等、再开一页。冷却期间后台页照样静默读(用户事后在留着的页面里完成了
// 验证,后台页就能读到)。
constexpr auto kCooldown = std::chrono::minutes(10);
// 显示给用户的提示(进度行)。
constexpr const char* kHumanCheckPrompt = "360 搜索需要人机验证：已在右侧浏览器打开 360 页面，请在页面里完成验证";

// 串行化:并发的搜索排队,第一次让用户验证,后面的后台页直接读(验证结果在 Cookie 里)。
// 等锁期间能被中止。
std::timed_mutex& browser_mu() {
    static std::timed_mutex m;
    return m;
}

// 会话 → 冷却到期时间。只在持有 browser_mu 时访问。
std::map<std::string, Clock::time_point>& cooldown_by_session() {
    static std::map<std::string, Clock::time_point> cooldowns;
    return cooldowns;
}

// 与主题工具同一条件:能问用户、不是 headless / goal 无人值守 / 提问策略为拒绝。
bool interactive_user_possible(const ToolContext& context) {
    if (headless::active() || !context.ask_user_questions) return false;
    if (context.goal_unattended_active && context.goal_unattended_active()) return false;
    return !(context.question_policy && context.question_policy().policy == QuestionPolicy::Deny);
}

std::mutex& override_mu() {
    static std::mutex m;
    return m;
}

So360BrowserSearchFn& override_fn() {
    static So360BrowserSearchFn fn;
    return fn;
}

std::function<std::string(const std::string&)>& url_override() {
    static std::function<std::string(const std::string&)> fn;
    return fn;
}

std::string page_url(const std::string& query) {
    std::lock_guard<std::mutex> lk(override_mu());
    return url_override() ? url_override()(query) : so360_search_url(query);
}

bool aborted(const ToolContext& context) {
    return context.abort_flag && context.abort_flag->load();
}

bool sleep_unless_aborted(const ToolContext& context, std::chrono::milliseconds duration) {
    const auto end = Clock::now() + duration;
    while (Clock::now() < end) {
        if (aborted(context)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return !aborted(context);
}

json evaluate(agent_browser::AgentBrowserCdpClient& client, const std::string& expression,
              const ToolContext& context, std::string& error) {
    const json response = client.command(
        "Runtime.evaluate",
        {{"expression", expression}, {"awaitPromise", true}, {"returnByValue", true}},
        kCommandTimeout, context.abort_flag, error);
    if (!error.empty()) return nullptr;
    if (response.contains("exceptionDetails")) {
        error = "page script failed";
        return nullptr;
    }
    return response.value("result", json::object()).value("value", json(nullptr));
}

// 页面状态求值脚本。搜索词以 JSON 字面量嵌入;match = 地址里的 q 参数等于它(验证通过后
// 360 跳回别的地址时据此重开搜索页)。where 只取域名与路径,用于日志。
std::string page_state_script(const std::string& query) {
    return "(() => { const q = " + json(query).dump(-1, ' ', false, json::error_handler_t::replace) +
           "; let match = false; try { match = new URL(location.href).searchParams.get('q') === q; }"
           " catch (e) {} return {ready: document.readyState, title: document.title,"
           " results: document.querySelectorAll('li.res-list').length, match,"
           " blank: location.href === 'about:blank', where: location.host + location.pathname,"
           " visible: document.visibilityState === 'visible'}; })()";
}

std::vector<SearchHit> read_hits(agent_browser::AgentBrowserCdpClient& client, int limit,
                                 const ToolContext& context) {
    std::string error;
    const json html = evaluate(client, "document.documentElement.outerHTML", context, error);
    if (!error.empty() || !html.is_string()) return {};
    return so360_hits_from_html(html.get<std::string>(), limit);
}

// 后台页得出的结论。step 为 Wait 表示没得出结论(error 说明原因)。
struct BackgroundRead {
    So360PageStep step = So360PageStep::Wait;
    std::vector<SearchHit> hits;
    std::string title;
    std::string where;
    std::string error;
};

BackgroundRead watch_background_page(agent_browser::AgentBrowserCdpClient& client,
                                     const std::string& query, int limit,
                                     const ToolContext& context) {
    BackgroundRead read;
    const auto script = page_state_script(query);
    const auto started = Clock::now();
    So360PageStep last = So360PageStep::Wait;
    int same = 0;
    int failures = 0;
    while (Clock::now() - started < kBackgroundWait) {
        if (!sleep_unless_aborted(context, kPollInterval)) {
            read.error = "aborted";
            return read;
        }
        std::string error;
        const json page = evaluate(client, script, context, error);
        if (!error.empty()) {
            if (++failures >= 3) {
                read.error = "the built-in browser page stopped responding";
                return read;
            }
            continue;
        }
        failures = 0;
        const auto step = so360_page_step(page);
        same = step == last ? same + 1 : 1;
        last = step;
        read.title = page.value("title", std::string{});
        read.where = page.value("where", std::string{});
        if (step == So360PageStep::Read) {
            read.hits = read_hits(client, limit, context);
            if (read.hits.empty()) {
                read.error = "the 360 results page in the built-in browser could not be read";
            } else {
                read.step = step;
            }
            return read;
        }
        const bool settled = same >= kSettledChecks ||
            (step == So360PageStep::Challenge && so360_title_looks_like_challenge(read.title));
        if (step != So360PageStep::Wait && settled) {
            read.step = step;
            return read;
        }
    }
    // 一直停在认不出的页面上(不是结果页、也不像在加载):按被拦处理。
    if (last == So360PageStep::Challenge) {
        read.step = last;
        return read;
    }
    read.error = "the 360 page did not load in the built-in browser";
    return read;
}

void close_page(agent_browser::AgentBrowserCdpClient& client) {
    std::string ignored;
    // 不传中止标志:回合被中止时也要把页面关掉。
    client.close_page(kCommandTimeout, nullptr, ignored);
}

} // namespace

So360PageStep so360_page_step(const json& page) {
    if (!page.is_object() || page.value("blank", false)) return So360PageStep::Wait;
    if (page.value("ready", std::string{}) != "complete") return So360PageStep::Wait;
    const auto results = page.find("results");
    if (results != page.end() && results->is_number_integer() && results->get<long long>() > 0) {
        return So360PageStep::Read;
    }
    const auto title = page.value("title", std::string{});
    // 验证页的标题也可能以「_360搜索」结尾:先认验证字样,别当成「没结果」。
    if (so360_title_looks_like_challenge(title)) return So360PageStep::Challenge;
    if (title.size() >= kResultsTitleSuffix.size() &&
        std::string_view(title).substr(title.size() - kResultsTitleSuffix.size()) ==
            kResultsTitleSuffix) {
        return So360PageStep::NoResults;
    }
    // 加载完了,既不是结果页也认不出:网关页、反爬页、跳到别处。
    return So360PageStep::Challenge;
}

So360BrowserOutcome so360_search_in_browser(const std::string& query, int limit,
                                            const ToolContext& context,
                                            const So360BrowserProgressFn& progress) {
    So360BrowserOutcome out;
    if (!interactive_user_possible(context)) {
        out.error = "no interactive user is available to complete it";
        return out;
    }
    std::unique_lock<std::timed_mutex> lock(browser_mu(), std::defer_lock);
    while (!lock.try_lock_for(std::chrono::milliseconds(200))) {
        if (aborted(context)) {
            out.error = "aborted";
            return out;
        }
    }

    agent_browser::AgentBrowserCdpClient client;
    std::string error;
    if (!client.connect(kConnectTimeout, context.abort_flag, error)) {
        LOG_INFO("[web_search] so360: desktop browser unavailable");
        return out;
    }
    const json owner = agent_browser::agent_browser_owner_from_context(context);
    client.set_owner(owner);
    const std::string key = owner.is_object() ? owner.value("root_session_id", std::string{})
                                              : std::string{};

    // 1. 后台页:用户看不到(不进页签、不当默认目标)。浏览器带着 Cookie,360 常常直接给
    //    结果;没被拦就在这里读完,不打扰用户。不支持后台页的桌面版(macOS)跳过这一步。
    out.attempted = true;
    if constexpr (agent_browser::kAgentBrowserBackgroundPages) {
        if (!client.create_page(kCommandTimeout, context.abort_flag, error, true)) {
            LOG_WARN("[web_search] so360: could not open a background browser page");
            out.attempted = false;
            return out;
        }
        client.command("Page.navigate", {{"url", page_url(query)}}, kCommandTimeout,
                       context.abort_flag, error);
        BackgroundRead read;
        if (error.empty()) {
            read = watch_background_page(client, query, limit, context);
        } else {
            read.error = "could not open the 360 page in the built-in browser";
        }
        close_page(client);
        if (!read.hits.empty()) {
            LOG_INFO("[web_search] so360 results read in a background browser page");
            out.hits = std::move(read.hits);
            return out;
        }
        if (read.step == So360PageStep::NoResults) {
            out.error = "360 returned no results";
            return out;
        }
        if (read.step != So360PageStep::Challenge) {
            out.error = read.error;
            return out;
        }
        LOG_INFO("[web_search] so360 background page was blocked: title \"" + read.title +
                 "\" at " + read.where);
    }

    // 2. 后台页也被拦:另开一页显示给用户,让用户完成验证。
    auto& cooldowns = cooldown_by_session();
    if (const auto until = cooldowns.find(key); until != cooldowns.end()) {
        if (Clock::now() < until->second) {
            out.error = "the last 360 human check in this conversation was not completed, so it "
                        "is not asked again for 10 minutes";
            return out;
        }
        cooldowns.erase(until);
    }
    const auto give_up = [&cooldowns, &key, &out](std::string reason) {
        cooldowns[key] = Clock::now() + kCooldown;
        out.error = std::move(reason);
        return out;
    };
    error.clear();
    // 按会话身份建普通页:前端会把它在右侧打开并切到前台,用户直接看到 360 页面。
    if (!client.create_page(kCommandTimeout, context.abort_flag, error)) {
        out.error = "could not open the 360 page in the built-in browser";
        return out;
    }
    client.command("Page.navigate", {{"url", page_url(query)}}, kCommandTimeout,
                   context.abort_flag, error);
    if (!error.empty()) {
        close_page(client);
        out.error = "could not open the 360 page in the built-in browser";
        return out;
    }
    out.shown = true;
    LOG_INFO("[web_search] so360 human check: waiting for the user in the built-in browser");
    if (progress) progress(kHumanCheckPrompt);

    const auto started = Clock::now();
    const auto script = page_state_script(query);
    bool ever_visible = false;
    std::optional<Clock::time_point> loaded_since;
    bool saw_challenge = false;
    bool renavigated = false;
    int failures = 0;
    int empty_checks = 0;
    while (Clock::now() - started < kHumanCheckWait) {
        if (!sleep_unless_aborted(context, kPollInterval)) {
            close_page(client);
            out.error = "aborted";
            return out;
        }
        error.clear();
        const json page = evaluate(client, script, context, error);
        if (!error.empty()) {
            // 用户关掉了页面(或页面进程重启):连续失败就不再等。
            if (++failures >= 3) return give_up("the 360 page in the built-in browser was closed");
            continue;
        }
        failures = 0;
        // 新建页刚出来那一下会短暂报 visible(桌面版还没摆放它),首次检查在 1 秒后,不受影响。
        ever_visible = ever_visible || page.value("visible", false);
        if (!loaded_since && page.value("ready", std::string{}) == "complete" &&
            !page.value("blank", false)) {
            loaded_since = Clock::now();
        }
        // 页面留着不关:用户回到这个会话(或把窗口还原)时就能看到并完成验证,之后的后台页
        // 直接读得到结果。冷却防止没人看时每次搜索都再开一页。
        if (!ever_visible && loaded_since && Clock::now() - *loaded_since >= kUnseenGiveUp) {
            return give_up("the 360 page was opened in the ACECode Desktop browser but nobody "
                           "has looked at it (this conversation is not open there, or the window "
                           "is minimized); it stays open, and searching again after the user "
                           "completes it will work");
        }
        const auto title = page.value("title", std::string{});
        if (so360_title_looks_like_challenge(title)) saw_challenge = true;
        // 验证通过后 360 若跳回不带原搜索词的地址,重新打开一次这次的搜索页。
        if (saw_challenge && !renavigated && !page.value("match", false) &&
            page.value("ready", std::string{}) == "complete" &&
            !so360_title_looks_like_challenge(title)) {
            renavigated = true;
            error.clear();
            client.command("Page.navigate", {{"url", page_url(query)}}, kCommandTimeout,
                           context.abort_flag, error);
            continue;
        }
        const auto step = so360_page_step(page);
        if (step == So360PageStep::Read) {
            out.hits = read_hits(client, limit, context);
            if (!out.hits.empty()) {
                close_page(client);
                LOG_INFO("[web_search] so360 results read after a human check");
                return out;
            }
        } else if (step == So360PageStep::NoResults) {
            if (++empty_checks >= kSettledChecks) {
                close_page(client);
                out.error = "360 returned no results";
                return out;
            }
            continue;
        }
        empty_checks = 0;
    }
    return give_up("the 360 human check was not completed within 3 minutes");
}

void set_so360_browser_search_for_testing(So360BrowserSearchFn fn) {
    std::lock_guard<std::mutex> lk(override_mu());
    override_fn() = std::move(fn);
}

void set_so360_page_url_for_testing(std::function<std::string(const std::string&)> fn) {
    std::lock_guard<std::mutex> lk(override_mu());
    url_override() = std::move(fn);
}

So360BrowserSearchFn current_so360_browser_search() {
    std::lock_guard<std::mutex> lk(override_mu());
    if (override_fn()) return override_fn();
    return [](const std::string& query, int limit, const ToolContext& context,
              const So360BrowserProgressFn& progress) {
        return so360_search_in_browser(query, limit, context, progress);
    };
}

} // namespace acecode::web_search
