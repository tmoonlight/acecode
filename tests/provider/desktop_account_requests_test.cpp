// 桌面登录(账号)模型的请求策略:会话缓存键、令牌按次获取与被拒后换新、
// 账号服务不可达与已登出的区分、限流封顶。
// 账号模型固定发往 DesktopCatalog::endpoint + "/responses",与 ACEModel 目录地址
// 不是同一个主机,凡是「按地址认 ACEModel」的策略都要单独覆盖它。

#include "provider/openai_provider.hpp"
#include "provider/openai_responses.hpp"
#include "provider/openai_responses_provider.hpp"
#include "test_support/network/local_http_server.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace {

using namespace acecode;
using Json = nlohmann::json;
using acecode::test::LocalHttpServer;

template<class Provider>
class Exposed : public Provider {
public:
    using Provider::Provider;
    using Provider::build_request_body;
    using Provider::remove_rejected_prompt_cache_key;
};

using ChatProvider = Exposed<OpenAiCompatProvider>;
using ResponsesProvider = Exposed<OpenAiResponsesProvider>;

// 把「账号地址」指到本机假服务上,其余行为与正式 provider 完全相同。
class LocalAccountProvider : public OpenAiResponsesProvider {
public:
    using OpenAiResponsesProvider::OpenAiResponsesProvider;
protected:
    bool is_account_endpoint(const std::string&) const override { return true; }
};

std::vector<ChatMessage> messages() {
    ChatMessage message;
    message.role = "user";
    message.content = "cache test";
    return {message};
}

std::string completed_stream() {
    const Json response = {{"id", "resp_1"}, {"object", "response"}, {"status", "completed"},
        {"output", Json::array({{{"id", "msg_1"}, {"type", "message"}, {"status", "completed"},
            {"role", "assistant"}, {"content", Json::array({{{"type", "output_text"},
                {"text", "ok"}, {"annotations", Json::array()}}})}}})},
        {"usage", {{"input_tokens", 8}, {"output_tokens", 3}, {"total_tokens", 11}}}};
    return "data: " + Json{{"type", "response.completed"}, {"response", response}}.dump() + "\n\n";
}

int count(const std::vector<StreamEvent>& events, StreamEventType type) {
    int total = 0;
    for (const auto& event : events) total += event.type == type;
    return total;
}

const StreamEvent* last(const std::vector<StreamEvent>& events, StreamEventType type) {
    for (auto it = events.rbegin(); it != events.rend(); ++it) {
        if (it->type == type) return &*it;
    }
    return nullptr;
}

std::vector<StreamEvent> stream(OpenAiResponsesProvider& provider) {
    std::vector<StreamEvent> events;
    provider.chat_stream(messages(), {}, [&](const StreamEvent& event) { events.push_back(event); });
    return events;
}

// 记录每个请求带的 Authorization,由回调决定应答。线程安全:httplib 在工作线程里调。
struct SeenTokens {
    std::mutex mu;
    std::vector<std::string> values;
    std::string add(const httplib::Request& request) {
        std::lock_guard<std::mutex> lock(mu);
        values.push_back(request.get_header_value("Authorization"));
        return values.back();
    }
    std::vector<std::string> all() {
        std::lock_guard<std::mutex> lock(mu);
        return values;
    }
};

template<class Provider>
void expect_cache_key(const std::string& url, const std::string& mode, bool supported) {
    ProviderRequestOptions options;
    options.endpoint_mode = mode;
    Provider provider(url, "", "aurora", OpenAiConfig::kDefaultStreamTimeoutMs, {}, options);
    ChatRequestOptions call;
    call.prompt_cache_key = "parent-session";
    const auto body = provider.build_request_body(messages(), {}, true, false, &call);
    EXPECT_EQ(body.contains("prompt_cache_key"), supported) << url;
}

// 触发场景:桌面登录后选账号模型,主会话在工具调用前后各请求一次,期间子会话也用
//           同一个 provider;另有不带会话键的调用。
// 期望行为:主会话两次请求带同一个 prompt_cache_key,子会话带自己的,没有会话键的
//           调用不带该字段;流式、非流式、压缩请求一致,转成 Responses 报文后仍在。
// 回归:1.0.53 只认 ACEModel 目录地址和 api.openai.com,账号地址一律不带
//       键。中转的账号通道只原样转发客户端的键、自己不补,上游就拿不到任何会话
//       标识,一段会话 38 次请求累计输入 3,968,200 token 只命中 384,640。
TEST(DesktopAccountRequests, ResponsesCarryTheSessionCacheKey) {
    ResponsesProvider provider(DesktopCatalog::endpoint, "", "aurora");
    const auto history = messages();
    for (const auto* session : {"parent-session", "child-session", "parent-session"}) {
        ChatRequestOptions call;
        call.prompt_cache_key = session;
        for (const bool streaming : {false, true}) {
            for (const bool compaction : {false, true}) {
                auto body = provider.build_request_body(history, {}, streaming, compaction, &call);
                std::string error;
                body = build_openai_responses_request(body, &history, &error);
                ASSERT_TRUE(error.empty()) << error;
                EXPECT_EQ(body["prompt_cache_key"], session);
            }
        }
    }
    ChatRequestOptions no_session;
    EXPECT_FALSE(provider.build_request_body(history, {}, false, false, &no_session)
                     .contains("prompt_cache_key"));
}

// 触发场景:用户不走登录,而是在模型设置里手填 acecode.cc 这个地址加自己的密钥,
//           协议选 Responses 或 Chat Completions(手动添加自定义模型时默认是后者);
//           地址写法可能带大写、默认端口、结尾斜杠或完整 URL。另有只是长得像的地址。
// 期望行为:acecode.cc 与 ACEModel 目录地址是同一个服务,两种协议都带会话缓存键;
//           协议、端口、主机、路径不同的地址不带。
// 回归:实测(gpt-6-luna,一个会话 10 次请求)手填 acecode.cc 走 Chat Completions
//       时不带键,第一次之后的命中率只有 11%(钱包密钥)和 45%(普通密钥);
//       同样的请求带键的接法是 99% 以上。
TEST(DesktopAccountRequests, ManualAccountAddressSendsTheCacheKeyOnBothProtocols) {
    for (const auto* base : {"https://acecode.cc/aceapi/v1",
                             "https://ACECODE.CC:443/aceapi/v1/"}) {
        expect_cache_key<ResponsesProvider>(base, "base_url", true);
        expect_cache_key<ChatProvider>(base, "base_url", true);
    }
    expect_cache_key<ResponsesProvider>(
        "https://acecode.cc/aceapi/v1/responses?probe=1", "full_url", true);
    expect_cache_key<ChatProvider>(
        "https://acecode.cc/aceapi/v1/chat/completions", "full_url", true);
    for (const auto* base : {"http://acecode.cc/aceapi/v1",
                             "https://acecode.cc:8443/aceapi/v1",
                             "https://acecode.cc.evil.test/aceapi/v1",
                             "https://acecode.cc@evil.test/aceapi/v1",
                             "https://evil.test/acecode.cc/aceapi/v1",
                             "https://customers.acecode.cc/aceapi/v1",
                             "https://acecode.cc/v1",
                             "https://acecode.cc/aceapi/v10"}) {
        expect_cache_key<ResponsesProvider>(base, "base_url", false);
        expect_cache_key<ChatProvider>(base, "base_url", false);
    }
    expect_cache_key<ResponsesProvider>(
        "https://acecode.cc/aceapi/v1/responses/extra", "full_url", false);
    expect_cache_key<ResponsesProvider>(
        "https://acecode.cc/aceapi/v1/chat/completions", "full_url", false);
}

// 触发场景:带着账号令牌来源的 provider,地址却不是账号地址本身:只是写法不同
//           (大写、默认端口、结尾斜杠、多了查询参数),或者是别的主机。
// 期望行为:缓存键的判断放宽到「同一个服务」之后,账号令牌的范围仍然是逐字符相同
//           的那一个地址。其余地址一律不向账号要令牌、不发请求,按未登录结束。
// 回归防护:两个判断如果又合成一个,放宽缓存键就等于把登录令牌发给了别的地址。
TEST(DesktopAccountRequests, AccountTokenStaysOnTheExactAccountAddress) {
    for (const auto* url : {"https://ACECODE.CC:443/aceapi/v1/responses",
                            "https://acecode.cc/aceapi/v1/responses?probe=1",
                            "https://acecode.cc.evil.test/aceapi/v1/responses",
                            "https://ge.bigjuan.xyz/aceapi/v1/responses"}) {
        SCOPED_TRACE(url);
        ProviderRequestOptions options;
        options.endpoint_mode = "full_url";
        OpenAiResponsesProvider provider(url, "", "aurora", 3000, {}, options);
        int asked = 0;
        provider.set_account_token_source([&](const std::string&) {
            ++asked;
            return DesktopAccessToken{"account-token", false};
        });
        const auto events = stream(provider);
        EXPECT_EQ(asked, 0);
        const auto* error = last(events, StreamEventType::Error);
        ASSERT_NE(error, nullptr);
        EXPECT_EQ(error->provider_error.status_code, 401);
        EXPECT_NE(error->error.find("login required"), std::string::npos);
    }
}

// 触发场景:向 ACEModel 服务(目录地址或 acecode.cc,两种协议)发请求,调用带着会话
//           缓存键;另有不带键的调用、别的服务的地址、用户自己配了同名请求头、
//           键里有不适合放进请求头的字符。
// 期望行为:带键的调用多一个 X-Session-Id 请求头,值就是会话键(含不可见字符或
//           过长时改用哈希);其余情况不加,用户自己配的值不被覆盖。
// 回归:中转的普通密钥通道处理 Chat Completions 时会重新组装请求,请求体里的
//       prompt_cache_key 被丢掉,每个请求在上游都是新的缓存身份。实测只带请求体
//       里的键 4 次请求 0 命中,加上这个请求头后第 2 次起全中。
TEST(DesktopAccountRequests, AceModelRequestsCarryTheSessionHeader) {
    ProviderRequestOptions options;
    ChatRequestOptions call;
    call.prompt_cache_key = "20261215_101112_ab12";
    std::string error;
    for (const auto* url : {"https://ge.bigjuan.xyz/aceapi/v1/chat/completions",
                            "https://ge.bigjuan.xyz/aceapi/v1/responses",
                            "https://acecode.cc/aceapi/v1/chat/completions",
                            "https://ACECODE.CC:443/aceapi/v1/responses?probe=1"}) {
        const auto headers = options.resolve_headers({}, url, &call, error);
        ASSERT_TRUE(headers.has_value()) << error;
        ASSERT_EQ(headers->count("X-Session-Id"), 1u) << url;
        EXPECT_EQ(headers->at("X-ACE-Client"), "ACECode") << url;
        EXPECT_EQ(headers->at("X-Session-Id"), call.prompt_cache_key) << url;
    }
    for (const auto* url : {"https://api.openai.com/v1/responses",
                            "https://acecode.cc.evil.test/aceapi/v1/responses",
                            "http://acecode.cc/aceapi/v1/chat/completions",
                            "https://acecode.cc/aceapi/v1/models"}) {
        const auto headers = options.resolve_headers({}, url, &call, error);
        ASSERT_TRUE(headers.has_value()) << error;
        EXPECT_EQ(headers->count("X-Session-Id"), 0u) << url;
        EXPECT_EQ(headers->count("X-ACE-Client"), 0u) << url;
    }
    const char* chat = "https://acecode.cc/aceapi/v1/chat/completions";
    for (const auto* url : {chat, "https://ge.bigjuan.xyz/aceapi/v1/messages",
                            "https://acecode.cc/aceapi/v1/responses"}) {
        const auto defaults = options.resolve_headers({}, url, nullptr, error);
        ASSERT_TRUE(defaults) << error;
        EXPECT_EQ(defaults->at("X-ACE-Client"), "ACECode");
        const RequestHeaders custom{{"x-ACE-client", "custom"}, {"User-Agent", "my-agent"}};
        const auto overridden = options.resolve_headers(custom, url, nullptr, error);
        ASSERT_TRUE(overridden) << error;
        EXPECT_EQ(*overridden, custom);
    }
    ChatRequestOptions no_key;
    EXPECT_EQ(options.resolve_headers({}, chat, &no_key, error)->count("X-Session-Id"), 0u);
    EXPECT_EQ(options.resolve_headers({}, chat, nullptr, error)->count("X-Session-Id"), 0u);

    const auto configured = options.resolve_headers({{"x-session-id", "mine"}}, chat, &call, error);
    ASSERT_TRUE(configured.has_value()) << error;
    EXPECT_EQ(configured->count("X-Session-Id"), 0u);
    EXPECT_EQ(configured->at("x-session-id"), "mine");
    const auto affinity = options.resolve_headers({{"x-Session-Affinity", "mine"}}, chat, &call, error);
    ASSERT_TRUE(affinity.has_value()) << error;
    EXPECT_EQ(affinity->count("X-Session-Id"), 0u);
    EXPECT_EQ(affinity->at("x-Session-Affinity"), "mine");

    ChatRequestOptions odd;
    odd.prompt_cache_key = "会话 one\r\ntwo";
    const auto hashed = options.resolve_headers({}, chat, &odd, error);
    ASSERT_TRUE(hashed.has_value()) << error;
    const auto value = hashed->at("X-Session-Id");
    EXPECT_EQ(value.size(), 64u);
    EXPECT_EQ(value.find_first_not_of("0123456789abcdef"), std::string::npos);
    // 子请求(裁决、侧边对话)的键是「会话 id/用途」这种形式,原样可放进请求头。
    ChatRequestOptions sub;
    sub.prompt_cache_key = "20261215_101112_ab12/advisor";
    EXPECT_EQ(options.resolve_headers({}, chat, &sub, error)->at("X-Session-Id"),
              sub.prompt_cache_key);
}

// 触发场景:账号地址明确回 400「不支持 prompt_cache_key」;另有一次 500 带着同样的正文。
// 期望行为:只有明确的字段拒绝才去掉该字段重发,并只对这个地址加模型记住;换模型后
//           重新带键。500 不触发降级,请求体原样不动。
TEST(DesktopAccountRequests, CacheKeyRejectionFallsBackPerEndpointAndModel) {
    ResponsesProvider provider(DesktopCatalog::endpoint, "", "aurora");
    provider.set_prompt_cache_key("session");
    const char* rejection =
        R"({"error":{"param":"prompt_cache_key","code":"unsupported_parameter"}})";
    auto body = provider.build_request_body(messages(), {});
    const auto original = body;
    EXPECT_FALSE(provider.remove_rejected_prompt_cache_key(
        body, provider.request_url(), 500, rejection));
    EXPECT_EQ(body, original);
    EXPECT_TRUE(provider.remove_rejected_prompt_cache_key(
        body, provider.request_url(), 400, rejection));
    EXPECT_FALSE(body.contains("prompt_cache_key"));
    EXPECT_FALSE(provider.build_request_body(messages(), {}).contains("prompt_cache_key"));
    provider.set_model("moonlight");
    EXPECT_EQ(provider.build_request_body(messages(), {})["prompt_cache_key"], "session");
}

// 触发场景:令牌在取到之后、服务端读到之前被别处的续期换掉(另一个请求或另一个
//           ACECode 进程续了同一份登录),服务端对旧令牌回 401。流式与非流式各一次。
// 期望行为:带着被拒的令牌向账号再要一次,用新令牌原样重发并成功;不算重试、不发
//           Retry 事件。
// 回归:令牌只在调用开始取一次,401 直接以「desktop authorization expired」结束回合。
TEST(DesktopAccountRequests, RejectedTokenIsReplacedOnceWithoutCountingARetry) {
    for (const bool streaming : {true, false}) {
        SCOPED_TRACE(streaming ? "stream" : "non-stream");
        SeenTokens seen;
        LocalHttpServer server([&](httplib::Server& http) {
            http.Post("/v1/responses", [&](const httplib::Request& request, httplib::Response& reply) {
                if (seen.add(request) == "Bearer stale") {
                    reply.status = 401;
                    reply.set_content(R"({"error":{"message":"desktop authorization expired"}})",
                        "application/json");
                    return;
                }
                const auto body = Json::parse(request.body);
                if (body.value("stream", false)) {
                    reply.set_content(completed_stream(), "text/event-stream");
                } else {
                    reply.set_content(R"({"id":"resp_1","object":"response","status":"completed",)"
                        R"("output":[{"id":"msg_1","type":"message","status":"completed",)"
                        R"("role":"assistant","content":[{"type":"output_text","text":"ok",)"
                        R"("annotations":[]}]}]})", "application/json");
                }
            });
        });
        LocalAccountProvider provider(server.url(), "", "aurora", 5000);
        std::vector<std::string> asked;
        provider.set_account_token_source([&](const std::string& rejected) {
            asked.push_back(rejected);
            return DesktopAccessToken{rejected == "stale" ? "fresh" : "stale", false};
        });
        if (streaming) {
            const auto events = stream(provider);
            EXPECT_EQ(count(events, StreamEventType::Done), 1);
            EXPECT_EQ(count(events, StreamEventType::Retry), 0);
            EXPECT_EQ(count(events, StreamEventType::Error), 0);
        } else {
            EXPECT_EQ(provider.chat(messages(), {}).content, "ok");
        }
        EXPECT_EQ(asked, (std::vector<std::string>{"", "stale"}));
        EXPECT_EQ(seen.all(), (std::vector<std::string>{"Bearer stale", "Bearer fresh"}));
    }
}

// 触发场景:换了新令牌之后服务端仍然回 401(账号被停用、服务端不认这台设备)。
// 期望行为:只换一次,第二个 401 原样报给上层并结束,不在两个令牌之间无限来回。
TEST(DesktopAccountRequests, SecondRejectionEndsTheRequest) {
    std::atomic<int> requests{0};
    LocalHttpServer server([&](httplib::Server& http) {
        http.Post("/v1/responses", [&](const httplib::Request&, httplib::Response& reply) {
            ++requests;
            reply.status = 401;
            reply.set_content(R"({"error":{"message":"desktop authorization expired"}})",
                "application/json");
        });
    });
    LocalAccountProvider provider(server.url(), "", "aurora", 5000);
    int asked = 0;
    provider.set_account_token_source([&](const std::string&) {
        return DesktopAccessToken{"token-" + std::to_string(++asked), false};
    });
    const auto events = stream(provider);
    EXPECT_EQ(requests.load(), 2);
    EXPECT_EQ(asked, 2);
    const auto* error = last(events, StreamEventType::Error);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->provider_error.status_code, 401);
    EXPECT_FALSE(error->provider_error.retryable);
}

// 触发场景:两个 ACECode 进程轮流续期同一份登录。本次调用先换过一次令牌,接着遇到
//           503 进入重试等待,等待期间令牌又被另一个进程作废,重试再次拿到 401。
// 期望行为:重试等待之后的那次尝试可以再换一次令牌并成功;每次尝试最多换一次,
//           所以服务端一直回 401 时仍然会停(见上一条用例)。
// 回归防护:「每次调用只换一次」会让这种情况在重试后以 401 结束回合。
TEST(DesktopAccountRequests, RefusalAfterARetryWaitIsReplacedAgain) {
    SeenTokens seen;
    LocalHttpServer server([&](httplib::Server& http) {
        http.Post("/v1/responses", [&](const httplib::Request& request, httplib::Response& reply) {
            const auto sent = seen.add(request);
            if (sent == "Bearer token-2") {
                reply.status = 503;
                reply.set_header("Retry-After", "0");  // 立即重试,测试不等退避
                reply.set_content(R"({"error":{"message":"overloaded"}})", "application/json");
            } else if (sent == "Bearer token-4") {
                reply.set_content(completed_stream(), "text/event-stream");
            } else {
                reply.status = 401;  // token-1、token-3:已被别处的续期作废
                reply.set_content(R"({"error":{"message":"desktop authorization expired"}})",
                    "application/json");
            }
        });
    });
    LocalAccountProvider provider(server.url(), "", "aurora", 5000);
    int asked = 0;
    std::vector<std::string> rejected_seen;
    provider.set_account_token_source([&](const std::string& rejected) {
        rejected_seen.push_back(rejected);
        return DesktopAccessToken{"token-" + std::to_string(++asked), false};
    });
    const auto events = stream(provider);
    EXPECT_EQ(seen.all(), (std::vector<std::string>{
        "Bearer token-1", "Bearer token-2", "Bearer token-3", "Bearer token-4"}));
    EXPECT_EQ(rejected_seen, (std::vector<std::string>{"", "token-1", "", "token-3"}));
    EXPECT_EQ(count(events, StreamEventType::Retry), 1);
    EXPECT_EQ(count(events, StreamEventType::Done), 1);
    EXPECT_EQ(count(events, StreamEventType::Error), 0);
}

// 触发场景:第一次请求遇到可重试的故障(503),等待期间令牌已经轮换。
// 期望行为:每次尝试都重新取令牌,重试带的是新的那个。
// 回归:请求头在重试循环之外只构造一次。限流等待最长 20 分钟,令牌只有 15 分钟且
//       每次续期都作废上一个,重试必然带着失效令牌拿到 401 结束回合。
TEST(DesktopAccountRequests, EveryAttemptFetchesItsOwnToken) {
    SeenTokens seen;
    std::atomic<int> requests{0};
    LocalHttpServer server([&](httplib::Server& http) {
        http.Post("/v1/responses", [&](const httplib::Request& request, httplib::Response& reply) {
            seen.add(request);
            if (++requests == 1) {
                reply.status = 503;
                reply.set_header("Retry-After", "0");  // 立即重试,测试不等退避
                reply.set_content(R"({"error":{"message":"overloaded"}})", "application/json");
                return;
            }
            reply.set_content(completed_stream(), "text/event-stream");
        });
    });
    LocalAccountProvider provider(server.url(), "", "aurora", 5000);
    int asked = 0;
    provider.set_account_token_source([&](const std::string&) {
        return DesktopAccessToken{"token-" + std::to_string(++asked), false};
    });
    const auto events = stream(provider);
    EXPECT_EQ(count(events, StreamEventType::Retry), 1);
    EXPECT_EQ(count(events, StreamEventType::Done), 1);
    EXPECT_EQ(seen.all(), (std::vector<std::string>{"Bearer token-1", "Bearer token-2"}));
}

// 触发场景:(1)续期时账号服务连不上,登录本身没有失效,稍后恢复;(2)确实已登出。
// 期望行为:(1)按网络故障走重试(Retry 事件的错误类型是 Network),恢复后请求照常
//           完成,期间不向模型地址发没有凭据的请求;(2)立即以不可重试的 401 结束,
//           一个请求都不发。
// 回归:两种情况都报不可重试的「ACECode login required」,续期那一下网络抖动就结束
//       回合,目标和定时任务被判成阻塞。
TEST(DesktopAccountRequests, AccountOutageIsRetriedAndSignOutIsTerminal) {
    std::atomic<int> requests{0};
    SeenTokens seen;
    LocalHttpServer server([&](httplib::Server& http) {
        http.Post("/v1/responses", [&](const httplib::Request& request, httplib::Response& reply) {
            ++requests;
            seen.add(request);
            reply.set_content(completed_stream(), "text/event-stream");
        });
    });
    {
        LocalAccountProvider provider(server.url(), "", "aurora", 5000);
        int asked = 0;
        provider.set_account_token_source([&](const std::string&) {
            return ++asked == 1 ? DesktopAccessToken{"", true} : DesktopAccessToken{"token", false};
        });
        const auto events = stream(provider);  // 本地退避基数 1 秒,这里会等一次
        ASSERT_EQ(count(events, StreamEventType::Retry), 1);
        const auto* retry = last(events, StreamEventType::Retry);
        EXPECT_EQ(retry->provider_error.kind, ProviderErrorKind::Network);
        EXPECT_TRUE(retry->provider_error.retryable);
        EXPECT_EQ(count(events, StreamEventType::Done), 1);
        EXPECT_EQ(count(events, StreamEventType::Error), 0);
        EXPECT_EQ(seen.all(), (std::vector<std::string>{"Bearer token"}));
    }
    requests = 0;
    {
        LocalAccountProvider provider(server.url(), "", "aurora", 5000);
        provider.set_account_token_source([](const std::string&) { return DesktopAccessToken{}; });
        const auto events = stream(provider);
        EXPECT_EQ(requests.load(), 0);
        EXPECT_EQ(count(events, StreamEventType::Retry), 0);
        const auto* error = last(events, StreamEventType::Error);
        ASSERT_NE(error, nullptr);
        EXPECT_EQ(error->provider_error.status_code, 401);
        EXPECT_FALSE(error->provider_error.retryable);
        EXPECT_NE(error->error.find("login required"), std::string::npos);
        const auto response = provider.chat(messages(), {});
        EXPECT_EQ(response.finish_reason, "error");
        EXPECT_EQ(requests.load(), 0);
    }
}

TEST(DesktopAccountRequests, ProfileDeniedStopsBeforeSendingOrRetrying) {
    OpenAiResponsesProvider provider(DesktopCatalog::endpoint, "", "aurora", 3000);
    int asked = 0;
    provider.set_account_token_source([&](const std::string&) {
        ++asked;
        return DesktopAccessToken{"", false, true};
    });
    const auto events = stream(provider);
    ASSERT_EQ(asked, 1);
    ASSERT_EQ(last(events, StreamEventType::Retry), nullptr);
    const auto* error = last(events, StreamEventType::Error);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->provider_error.status_code, 403);
    EXPECT_FALSE(error->provider_error.retryable);
}

// 触发场景:账号地址回 429,但响应没有带 X-ACEModel-Limit 头。
// 期望行为:与 ACEModel 目录地址同一口径,最多重试 2 次(共 3 个请求)后停下,
//           错误不可重试并带「请求受限」提示。
// 回归:限流封顶对账号地址只靠响应头认,没带头的 429 会无上限地重试下去。
TEST(DesktopAccountRequests, RateLimitIsCappedWithoutTheLimitHeader) {
    std::atomic<int> requests{0};
    LocalHttpServer server([&](httplib::Server& http) {
        http.Post("/v1/responses", [&](const httplib::Request&, httplib::Response& reply) {
            // 第 4 个请求回 400,封顶失效时测试也能结束而不是一直重试。
            reply.status = ++requests > 3 ? 400 : 429;
            reply.set_header("Retry-After", "0");
            reply.set_content(R"({"error":{"code":"rate_limit_reached"}})", "application/json");
        });
    });
    LocalAccountProvider provider(server.url(), "", "aurora", 5000);
    provider.set_account_token_source([](const std::string&) {
        return DesktopAccessToken{"token", false};
    });
    const auto events = stream(provider);
    EXPECT_EQ(requests.load(), 3);
    const auto* error = last(events, StreamEventType::Error);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->provider_error.status_code, 429);
    EXPECT_FALSE(error->provider_error.retryable);
}

} // namespace
