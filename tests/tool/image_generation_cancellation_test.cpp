#include <httplib.h>
#include <gtest/gtest.h>
#include "tool/image_generate/image_generation_client.hpp"
#include "tool/image_generate/image_generate_tool.hpp"
#include "utils/utf8_path.hpp"
#include "utils/uuid.hpp"
#include <filesystem>
#include <fstream>
#include "network/proxy_resolver.hpp"
#include "utils/abandonable_call.hpp"
#include "utils/joining_thread.hpp"
#include "utils/scope_exit.hpp"
#include <condition_variable>
#include <future>
#include <mutex>

namespace {
using namespace acecode;
using namespace acecode::image_generation;

TEST(ImageGenerationCancellation, AbandonsBlockedHttpAndDrainsOwnedResponse) {
    // 场景:本机 HTTP 服务已收到图片请求但尚未回应时取消。期望调用方立即返回
    // aborted,释放其输入/取消标记后迟到请求安全结束;原手工 detached 未纳入退出等待。
    auto& resolver = network::proxy_resolver();
    const auto previous = resolver.config_snapshot();
    NetworkConfig direct = previous;
    direct.proxy_mode = "off";
    resolver.init(direct);
    ScopeExit restore([previous] { network::proxy_resolver().init(previous); });
    struct Gate {
        std::mutex mu;
        std::condition_variable cv;
        bool entered = false, released = false;
    };
    auto gate = std::make_shared<Gate>();
    httplib::Server server;
    server.Post("/v1/images/generations", [gate](const httplib::Request&, httplib::Response& response) {
        std::unique_lock<std::mutex> lock(gate->mu);
        gate->entered = true;
        gate->cv.notify_all();
        gate->cv.wait_for(lock, std::chrono::seconds(5), [gate] { return gate->released; });
        response.set_content(R"({"data":[{"b64_json":"aW1hZ2U="}]})", "application/json");
    });
    const auto port = server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    JoiningThread serving([&server] { server.listen_after_bind(); });
    auto abort = std::make_shared<std::atomic<bool>>(false);
    auto promise = std::make_shared<std::promise<ImageResponse>>();
    auto response = promise->get_future();
    ImageRequest request;
    request.base_url = "http://127.0.0.1:" + std::to_string(port) + "/v1";
    request.model = "local-fixture";
    request.prompt = "local fixture";
    request.timeout_ms = 5000;
    JoiningThread calling([request, abort, promise] {
        try { promise->set_value(execute_image_request(request, abort.get())); }
        catch (...) { promise->set_exception(std::current_exception()); }
    });
    ScopeExit cleanup([&server, gate, abort] {
        abort->store(true);
        { std::lock_guard<std::mutex> lock(gate->mu); gate->released = true; }
        gate->cv.notify_all();
        wait_for_abandoned_work(std::chrono::seconds(6));
        server.stop();
    });
    {
        std::unique_lock<std::mutex> lock(gate->mu);
        ASSERT_TRUE(gate->cv.wait_for(lock, std::chrono::seconds(2), [gate] { return gate->entered; }));
    }
    abort->store(true);
    ASSERT_EQ(response.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    const auto result = response.get();
    EXPECT_TRUE(result.aborted);
    EXPECT_FALSE(result.ok);
    // 服务仍被门阻塞,因此这个结果不可能来自 HTTP 返回。
    { std::lock_guard<std::mutex> lock(gate->mu); EXPECT_FALSE(gate->released); }
}

TEST(ImageGenerationCancellation, PreCancelledRequestStartsNoNetworkWork) {
    // 场景:提交前取消。期望立即返回且不请求不存在的上游;
    // 原逻辑仍先启动后台 HTTP,浪费连接并延长退出收尾。
    ImageRequest request;
    request.base_url = "http://127.0.0.1:1/v1";
    request.timeout_ms = 5000;
    std::atomic<bool> abort{true};
    EXPECT_TRUE(execute_image_request(request, &abort).aborted);
}

class ImageDeliveryTest : public testing::Test {
protected:
    void SetUp() override {
        auto& resolver = network::proxy_resolver();
        previous = resolver.config_snapshot();
        auto direct = previous;
        direct.proxy_mode = "off";
        resolver.init(direct);
        auto accept = [this](const httplib::Request& req, httplib::Response& res) {
            ++posts;
            EXPECT_EQ(req.get_header_value("X-Ace-Image-Recovery"), "1");
            EXPECT_EQ(req.get_header_value("Authorization"), "Bearer synthetic");
            const auto id = req.get_header_value("Idempotency-Key");
            EXPECT_EQ(id.size(), 36U);
            if (req.path == "/v1/images/edits") EXPECT_TRUE(req.is_multipart_form_data());
            if (mode == "inline") {
                res.set_content(image, "application/json");
            } else if (mode == "redirect") {
                res.set_redirect("/v1/images/edits", 307);
            } else if (mode == "invalid") {
                res.set_content("truncated", "application/json");
            } else {
                res.set_content(nlohmann::json{{"image_result_id", mode == "mismatch" ? "wrong" : id}}.dump(),
                                "application/json");
            }
        };
        server.Post("/v1/images/generations", accept);
        server.Post("/v1/images/edits", accept);
        server.Get(R"(/v1/images/results/([0-9a-f-]+))",
                   [this](const httplib::Request& req, httplib::Response& res) {
            const int attempt = ++reads;
            EXPECT_EQ(req.get_header_value("Authorization"), "Bearer synthetic");
            if (attempt == 1) first_id = req.matches[1].str();
            EXPECT_EQ(first_id, req.matches[1].str());
            if (mode == "fail" || (mode == "eventual" && attempt < 4)) {
                res.status = 503;
            } else if (mode == "expired") {
                res.status = 404;
            } else if (mode == "cancel") {
                cancelled.store(true);
                res.status = 503;
            } else if (mode == "resume" && attempt == 1) {
                res.set_content_provider(image.size(), "application/json",
                    [this](size_t, size_t, httplib::DataSink& sink) {
                        sink.write(image.data(), 12);
                        return false;
                    });
            } else {
                if (mode == "resume") EXPECT_EQ(req.get_header_value("Range"), "bytes=12-");
                res.set_content(image, "application/json");
            }
        });
        const int port = server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        request.base_url = "http://127.0.0.1:" + std::to_string(port) + "/v1";
        request.model = "mock";
        request.api_key = "synthetic";
        request.prompt = "offline";
        request.timeout_ms = 8000;
        serving = JoiningThread([this] { server.listen_after_bind(); });
    }

    void TearDown() override {
        server.stop();
        if (serving.joinable()) serving.join();
        network::proxy_resolver().init(previous);
    }

    NetworkConfig previous;
    ImageRequest request;
    std::atomic<int> posts{0}, reads{0};
    std::atomic<bool> cancelled{false};
    std::string first_id;
    std::string mode;
    const std::string image = R"({"data":[{"b64_json":"aW1hZ2U=","width":1024,"height":1536}]})";
    httplib::Server server;
    JoiningThread serving;
};

TEST_F(ImageDeliveryTest, ResumesTruncatedEditWithRangeWithoutPostingAgain) {
    mode = "resume";
    const auto file = std::filesystem::path(testing::TempDir()) / (generate_uuid_v7() + ".png");
    std::ofstream(file, std::ios::binary) << "test";
    ScopeExit remove([&file] { std::error_code ec; std::filesystem::remove(file, ec); });
    request.reference_image_paths = {path_to_utf8(file)};
    const auto result = execute_image_request(request, nullptr);
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.b64_data, "aW1hZ2U=");
    EXPECT_EQ(result.width, 1024);
    EXPECT_EQ(posts.load(), 1);
    EXPECT_EQ(reads.load(), 2);
}

TEST_F(ImageDeliveryTest, RewrittenPromptAfterFailureOnlyDownloadsExistingResult) {
    mode = "eventual";
    AppConfig cfg;
    cfg.image_generation.base_url = request.base_url;
    cfg.image_generation.api_key = request.api_key;
    auto tool = create_image_generate_tool(cfg);
    ASSERT_TRUE(tool);
    ToolContext ctx;
    ctx.session_id = "offline";
    auto first = tool->execute(R"({"prompt":"first"})", ctx);
    EXPECT_FALSE(first.success);
    EXPECT_EQ(reads.load(), 3);
    auto second = tool->execute(R"({"prompt":"changed","reference_image_paths":["missing.png"]})", ctx);
    EXPECT_TRUE(second.success) << second.output;
    EXPECT_EQ(posts.load(), 1);
    EXPECT_EQ(reads.load(), 4);
}

TEST_F(ImageDeliveryTest, UncertainInlineFailureBlocksAnotherCharge) {
    mode = "invalid";
    AppConfig cfg;
    cfg.image_generation.base_url = request.base_url;
    cfg.image_generation.api_key = request.api_key;
    auto tool = create_image_generate_tool(cfg);
    ASSERT_TRUE(tool);
    ToolContext ctx;
    ctx.session_id = "offline";
    EXPECT_FALSE(tool->execute(R"({"prompt":"first"})", ctx).success);
    EXPECT_FALSE(tool->execute(R"({"prompt":"rewritten"})", ctx).success);
    EXPECT_EQ(posts.load(), 1);
    EXPECT_EQ(reads.load(), 0);
}

TEST_F(ImageDeliveryTest, ExpiredOutputNeverResubmits) {
    mode = "expired";
    const auto result = execute_image_request(request, nullptr);
    EXPECT_TRUE(result.delivery_uncertain);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(posts.load(), 1);
    EXPECT_EQ(reads.load(), 1);
}

TEST_F(ImageDeliveryTest, CancellationStopsFutureDownloads) {
    mode = "cancel";
    EXPECT_TRUE(execute_image_request(request, &cancelled).aborted);
    EXPECT_EQ(posts.load(), 1);
    EXPECT_EQ(reads.load(), 1);
}

TEST_F(ImageDeliveryTest, DoesNotFollowRedirectsOrMismatchedReceipts) {
    mode = "redirect";
    EXPECT_FALSE(execute_image_request(request, nullptr).ok);
    EXPECT_EQ(posts.load(), 1);
    mode = "mismatch";
    EXPECT_FALSE(execute_image_request(request, nullptr).ok);
    EXPECT_EQ(posts.load(), 2);
    EXPECT_EQ(reads.load(), 0);
}

TEST_F(ImageDeliveryTest, LegacyInlineSuccessNeedsNoRead) {
    mode = "inline";
    EXPECT_TRUE(execute_image_request(request, nullptr).ok);
    EXPECT_EQ(posts.load(), 1);
    EXPECT_EQ(reads.load(), 0);
}
} // namespace
