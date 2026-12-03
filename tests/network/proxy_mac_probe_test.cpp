// Temporary probe for the macOS verification branch only. NOT for master.
// It prints facts that can only be observed on a Mac and then fails on purpose:
// the CI run keeps the output of failing tests only.

#ifdef __APPLE__

#include <gtest/gtest.h>
#include <httplib.h>

#include "config/config.hpp"
#include "network/proxy_resolver.hpp"

#include <atomic>
#include <chrono>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

using namespace acecode::network;

namespace {

struct ProbePacServer {
    httplib::Server svr;
    int port = 0;
    std::thread th;
    std::atomic<int> hits{0};
    std::atomic<int> delay_ms{0};

    explicit ProbePacServer(std::string script) {
        svr.Get(R"(/.*\.pac)", [this, script](const httplib::Request&, httplib::Response& res) {
            ++hits;
            const int delay = delay_ms.load();
            if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            res.set_content(script, "application/x-ns-proxy-autoconfig");
        });
        port = svr.bind_to_any_port("127.0.0.1");
        th = std::thread([this] { svr.listen_after_bind(); });
        for (int i = 0; i < 50 && !svr.is_running(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ~ProbePacServer() {
        svr.stop();
        if (th.joinable()) th.join();
    }
    std::string url_for(const std::string& name) const {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        return "http://127.0.0.1:" + std::to_string(port) + "/" + name + "-" +
               std::to_string(stamp) + ".pac";
    }
};

const char* kProbeScript = R"(function FindProxyForURL(url, host) {
  if (host == "direct.test") return "DIRECT";
  return "PROXY 127.0.0.1:8080";
})";

std::string describe(const std::optional<ResolvedProxy>& res) {
    if (!res.has_value()) return "nullopt";
    return "url='" + res->url + "' source=" + res->source;
}

template <typename Fn>
long long timed_ms(Fn&& fn) {
    const auto started = std::chrono::steady_clock::now();
    fn();
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - started)
        .count();
}

} // namespace

TEST(ProxyMacProbe, ReportFacts) {
    std::ostringstream facts;

    const ResolvedProxy detected = auto_detect(acecode::NetworkConfig{}, "https://example.com");
    facts << "\n[1] auto_detect: source=" << detected.source << " url='" << detected.url
          << "' pac_url='" << detected.pac_url << "' auto_discovery=" << detected.pac_auto_detect
          << " bypass=" << detected.bypass.size() << "\n";

    {
        ProbePacServer server(kProbeScript);
        const std::string pac = server.url_for("cache");
        std::optional<ResolvedProxy> res;
        const auto first = timed_ms([&] { res = evaluate_system_pac(false, pac, "https://a.example/"); });
        facts << "[2] first evaluation: " << first << " ms -> " << describe(res)
              << " hits=" << server.hits.load() << "\n";
        const auto second = timed_ms([&] { res = evaluate_system_pac(false, pac, "https://a.example/"); });
        facts << "[2] same host again: " << second << " ms -> " << describe(res)
              << " hits=" << server.hits.load() << "\n";
        const auto third = timed_ms([&] { res = evaluate_system_pac(false, pac, "https://direct.test/"); });
        facts << "[2] other host: " << third << " ms -> " << describe(res)
              << " hits=" << server.hits.load() << "\n";
        const auto batch = timed_ms([&] {
            for (int i = 0; i < 20; ++i) res = evaluate_system_pac(false, pac, "https://a.example/");
        });
        facts << "[2] 20 more evaluations: " << batch << " ms total, hits=" << server.hits.load()
              << "\n";
    }

    {
        std::optional<ResolvedProxy> res;
        const auto elapsed = timed_ms([&] {
            res = evaluate_system_pac(false, "http://127.0.0.1:1/missing.pac", "https://www.so.com/");
        });
        facts << "[3] unreachable script: " << elapsed << " ms -> " << describe(res) << "\n";
    }

    {
        ProbePacServer server(kProbeScript);
        server.delay_ms = 12000;
        std::optional<ResolvedProxy> res;
        const auto slow = timed_ms([&] {
            res = evaluate_system_pac(false, server.url_for("slow"), "https://a.example/");
        });
        facts << "[4] script server answers after 12 s: " << slow << " ms -> " << describe(res)
              << " hits=" << server.hits.load() << "\n";
        server.delay_ms = 0;
        const auto after = timed_ms([&] {
            res = evaluate_system_pac(false, server.url_for("after-timeout"), "https://a.example/");
        });
        facts << "[4] next evaluation after the timeout: " << after << " ms -> " << describe(res)
              << "\n";
    }

    {
        std::optional<ResolvedProxy> res;
        const auto elapsed = timed_ms([&] { res = evaluate_system_pac(true, "", "https://www.so.com/"); });
        facts << "[5] auto discovery without a script URL: " << elapsed << " ms -> " << describe(res)
              << "\n";
    }

    facts << "[6] settings change flag right now: " << consume_system_proxy_change() << "\n";

    ADD_FAILURE() << "probe output (expected failure):" << facts.str();
}

#endif // __APPLE__
