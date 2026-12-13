#include "config/config.hpp"
#include "upgrade/check.hpp"
#include "upgrade/diagnostics.hpp"
#include "network/http.hpp"
#include "upgrade/manifest.hpp"
#include "upgrade/upgrade.hpp"
#include "utils/sha256.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>
#include <httplib.h>

#include <chrono>
#include <cstdlib>
#include <atomic>
#include <filesystem>
#include <functional>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

class UpgradeHttp : public testing::Test {
protected:
    std::filesystem::path home;
    std::optional<std::string> previous_home;
    acecode::RunMode previous_mode{};
#ifdef _WIN32
    static constexpr const char* home_name = "USERPROFILE";
    static void set_home(const std::string& value) { _putenv_s(home_name, value.c_str()); }
#else
    static constexpr const char* home_name = "HOME";
    static void set_home(const std::string& value) { setenv(home_name, value.c_str(), 1); }
#endif
    void SetUp() override {
        home = std::filesystem::temp_directory_path() / ("acecode-upgrade-http-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(home);
        if (const char* value = std::getenv(home_name)) previous_home = value;
        set_home(acecode::path_to_utf8(home));
        previous_mode = acecode::override_run_mode_for_test(acecode::RunMode::User);
    }
    void TearDown() override {
        if (previous_home) set_home(*previous_home);
        else {
#ifdef _WIN32
            _putenv_s(home_name, "");
#else
            unsetenv(home_name);
#endif
        }
        acecode::override_run_mode_for_test(previous_mode);
        std::error_code ec;
        std::filesystem::remove_all(home, ec);
    }
    std::string log_text() const {
        const auto logs = home / ".acecode" / "logs";
        std::string text;
        if (!std::filesystem::is_directory(logs)) return text;
        for (const auto& file : std::filesystem::directory_iterator(logs)) {
            std::ifstream in(file.path());
            text.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        return text;
    }
};

struct LocalHttpServer {
    httplib::Server svr;
    int port = 0;
    std::thread th;

    explicit LocalHttpServer(std::function<void(httplib::Server&)> setup) {
        setup(svr);
        port = svr.bind_to_any_port("127.0.0.1");
        th = std::thread([this] { svr.listen_after_bind(); });
        for (int i = 0; i < 50 && !svr.is_running(); ++i) {
            std::this_thread::sleep_for(10ms);
        }
    }

    ~LocalHttpServer() {
        svr.stop();
        if (th.joinable()) th.join();
    }

    std::string base_url() const {
        return "http://127.0.0.1:" + std::to_string(port) + "/";
    }
};

acecode::AppConfig upgrade_config_for(const LocalHttpServer& server) {
    acecode::AppConfig cfg;
    cfg.network.proxy_mode = "off";
    cfg.upgrade.base_url = server.base_url();
    cfg.upgrade.timeout_ms = 3000;
    return cfg;
}

std::string manifest_for(const std::string& version,
                         const std::string& target,
                         const std::string& file,
                         const std::string& sha) {
    return R"({
      "schema_version": 1,
      "latest": ")" + version + R"(",
      "releases": [
        {
          "version": ")" + version + R"(",
          "published_at": "2026-07-20T08:00:00Z",
          "notes": "New update history.",
          "packages": [
          {"target": ")" + target + R"(", "file": ")" + file + R"(", "sha256": ")" + sha + R"("}
        ]}
      ]
    })";
}

std::string current_manifest_target() {
    return acecode::upgrade::manifest_target_for_platform(
        acecode::upgrade::current_target());
}

} // namespace

TEST_F(UpgradeHttp, NoUpdateReturnsSuccessWithoutTui) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            std::string sha = acecode::sha256_hex("pkg");
            res.set_content(manifest_for("0.1.2", current_manifest_target(),
                                         "pkg.zip", sha), "application/json");
        });
    });

    std::ostringstream out;
    std::ostringstream err;
    int code = acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err);

    EXPECT_EQ(code, 0);
    EXPECT_NE(out.str().find("already up to date"), std::string::npos);
}

TEST_F(UpgradeHttp, UpgradeIgnoresLegacyTotalTimeout) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            std::this_thread::sleep_for(50ms);
            std::string sha = acecode::sha256_hex("pkg");
            res.set_content(manifest_for("0.1.2", current_manifest_target(),
                                         "pkg.zip", sha), "application/json");
        });
    });
    auto cfg = upgrade_config_for(server);
    cfg.upgrade.timeout_ms = 1;

    std::ostringstream out;
    std::ostringstream err;
    const int code = acecode::upgrade::run_upgrade_command(
        cfg, "acecode-test", "0.1.2", out, err);

    EXPECT_EQ(code, 0) << err.str();
    EXPECT_NE(out.str().find("already up to date"), std::string::npos);
}

TEST_F(UpgradeHttp, Manifest404ReturnsActionableError) {
    LocalHttpServer server([](httplib::Server&) {});

    std::ostringstream out;
    std::ostringstream err;
    int code = acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err);

    EXPECT_NE(code, 0);
    EXPECT_NE(err.str().find("manifest not found"), std::string::npos);
    EXPECT_NE(err.str().find("Upgrade log:"), std::string::npos);
    EXPECT_NE(log_text().find("\"http_status\":404"), std::string::npos);
    EXPECT_NE(log_text().find("\"outcome\":\"failed\""), std::string::npos);
}

TEST_F(UpgradeHttp, MissingCompatiblePackageReturnsActionableError) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(manifest_for(
                "9.9.9", "other-platform", "pkg.zip",
                acecode::sha256_hex("pkg")), "application/json");
        });
    });

    std::ostringstream out;
    std::ostringstream err;
    const int code = acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err);

    EXPECT_NE(code, 0);
    EXPECT_NE(err.str().find("no compatible update package is published"),
              std::string::npos);
    EXPECT_NE(err.str().find(acecode::upgrade::current_target()),
              std::string::npos);
    EXPECT_NE(err.str().find("Manifest latest: v9.9.9"), std::string::npos);
    EXPECT_EQ(out.str().find("already up to date"), std::string::npos);
}

TEST_F(UpgradeHttp, DownloadFailureReturnsBeforeApply) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            std::string sha = acecode::sha256_hex("pkg");
            res.set_content(manifest_for("9.9.9", current_manifest_target(),
                                         "pkg.zip", sha), "application/json");
        });
        s.Get("/pkg.zip", [](const httplib::Request&, httplib::Response& res) {
            res.status = 500;
            res.set_content("nope", "text/plain");
        });
    });

    std::ostringstream out;
    std::ostringstream err;
    std::vector<acecode::upgrade::UpgradeProgress> progress;
    int code = acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err, false,
        [&](const acecode::upgrade::UpgradeProgress& item) {
            progress.push_back(item);
        });

    EXPECT_NE(code, 0);
    EXPECT_NE(err.str().find("package request returned HTTP 500"), std::string::npos);
    EXPECT_NE(log_text().find("\"http_status\":500"), std::string::npos);
    EXPECT_NE(log_text().find("\"phase\":\"downloading\""), std::string::npos);
    ASSERT_GE(progress.size(), 2U);
    EXPECT_EQ(progress.front().phase, acecode::upgrade::UpgradePhase::Checking);
    EXPECT_EQ(progress.back().phase, acecode::upgrade::UpgradePhase::Downloading);
    EXPECT_EQ(progress.back().target_version, "9.9.9");
    EXPECT_STREQ(acecode::upgrade::upgrade_phase_name(progress.back().phase),
                 "downloading");
}

TEST_F(UpgradeHttp, DownloadAcceptHeaderAllowsCommonZipMimeTypes) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/pkg.zip", [](const httplib::Request& req, httplib::Response& res) {
            const std::string accept = req.get_header_value("Accept");
            if (accept.find("application/x-zip-compressed") == std::string::npos ||
                accept.find("*/*") == std::string::npos) {
                res.status = 406;
                return;
            }
            res.set_content("zip", "application/x-zip-compressed");
        });
    });

    const auto output = std::filesystem::temp_directory_path() /
        ("acecode-download-accept-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
         ".zip");
    std::uintmax_t last_progress = 0;
    int progress_calls = 0;
    auto result = acecode::upgrade::download_to_file(
        server.base_url() + "pkg.zip", output, 3000,
        [&](const acecode::upgrade::DownloadProgress& progress) {
            last_progress = progress.bytes_written;
            ++progress_calls;
        });

    EXPECT_TRUE(result.error.empty());
    EXPECT_EQ(result.status_code, 200);
    EXPECT_EQ(result.bytes_written, 3u);
    EXPECT_GT(progress_calls, 0);
    EXPECT_EQ(last_progress, 3u);
    std::error_code ec;
    EXPECT_EQ(std::filesystem::file_size(output, ec), 3u);
    std::filesystem::remove(output, ec);
}

TEST_F(UpgradeHttp, DownloadCanBeCancelledCooperatively) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/pkg.zip", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(std::string(256 * 1024, 'x'), "application/zip");
        });
    });

    const auto output = std::filesystem::temp_directory_path() /
        ("acecode-download-cancel-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
         ".zip");
    std::atomic<int> checks{0};
    auto result = acecode::upgrade::download_to_file(
        server.base_url() + "pkg.zip", output, 0,
        {},
        [&] { return checks.fetch_add(1) >= 2; });

    EXPECT_TRUE(result.cancelled);
    EXPECT_TRUE(result.error.empty());
    std::error_code ec;
    std::filesystem::remove(output, ec);
}

TEST_F(UpgradeHttp, UpgradeCancellationUsesDedicatedExitCodeBeforeInstall) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            const std::string body = "not-a-real-zip";
            res.set_content(manifest_for("9.9.9", current_manifest_target(),
                                         "pkg.zip", acecode::sha256_hex(body)),
                            "application/json");
        });
        s.Get("/pkg.zip", [](const httplib::Request&, httplib::Response& res) {
            res.set_content("not-a-real-zip", "application/zip");
        });
    });

    std::atomic<bool> cancel_requested{false};
    std::ostringstream out;
    std::ostringstream err;
    const int code = acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err, false,
        [&](const acecode::upgrade::UpgradeProgress& progress) {
            if (progress.phase == acecode::upgrade::UpgradePhase::Downloading &&
                progress.bytes_downloaded > 0) {
                cancel_requested.store(true);
            }
        },
        [&] { return cancel_requested.load(); });

    EXPECT_EQ(code, acecode::upgrade::kUpgradeCancelledExitCode);
    EXPECT_NE(err.str().find("update cancelled"), std::string::npos);
    EXPECT_EQ(out.str().find("Checksum: OK"), std::string::npos);
    EXPECT_NE(log_text().find("\"outcome\":\"cancelled\""), std::string::npos);
    EXPECT_NE(log_text().find("cancel_cleanup"), std::string::npos);
}

TEST_F(UpgradeHttp, VersionedPackageRedirectKeepsChecksumValidation) {
    LocalHttpServer cdn([](httplib::Server& s) {
        s.Get("/v9.9.9/acecode-windows-x64.zip", [](const httplib::Request&, httplib::Response& res) {
            res.set_content("unexpected", "application/zip");
        });
    });
    LocalHttpServer site([origin = cdn.base_url()](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(manifest_for("9.9.9", current_manifest_target(),
                "v9.9.9/acecode-windows-x64.zip", acecode::sha256_hex("expected")), "application/json");
        });
        s.Get("/v9.9.9/acecode-windows-x64.zip", [origin](const httplib::Request&, httplib::Response& res) {
            res.set_redirect(origin + "v9.9.9/acecode-windows-x64.zip", 302);
        });
    });

    std::ostringstream out, err;
    EXPECT_NE(acecode::upgrade::run_upgrade_command(
        upgrade_config_for(site), "acecode-test", "1.0.0", out, err, false), 0);
    EXPECT_NE(err.str().find("checksum mismatch"), std::string::npos) << err.str();
    EXPECT_NE(log_text().find(acecode::sha256_hex("unexpected")), std::string::npos);
}

TEST_F(UpgradeHttp, ChecksumMismatchReturnsBeforeExtraction) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            std::string sha = acecode::sha256_hex("expected");
            res.set_content(manifest_for("9.9.9", current_manifest_target(),
                                         "pkg.zip", sha), "application/json");
        });
        s.Get("/pkg.zip", [](const httplib::Request&, httplib::Response& res) {
            res.set_content("actual", "application/zip");
        });
    });

    std::ostringstream out;
    std::ostringstream err;
    std::vector<acecode::upgrade::UpgradeProgress> progress;
    int code = acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err, false,
        [&](const acecode::upgrade::UpgradeProgress& item) {
            progress.push_back(item);
        });

    EXPECT_NE(code, 0);
    EXPECT_NE(err.str().find("checksum mismatch"), std::string::npos);
    ASSERT_FALSE(progress.empty());
    EXPECT_EQ(progress.back().phase, acecode::upgrade::UpgradePhase::Verifying);
    EXPECT_EQ(progress.back().bytes_downloaded, std::string("actual").size());
    EXPECT_FALSE(progress.back().log_path.empty());
    EXPECT_NE(log_text().find(acecode::sha256_hex("expected")), std::string::npos);
    EXPECT_NE(log_text().find(acecode::sha256_hex("actual")), std::string::npos);
    EXPECT_NE(log_text().find("checksum mismatch"), std::string::npos);
    EXPECT_EQ(log_text().find("\"phase\":\"extracting\""), std::string::npos);
}

TEST_F(UpgradeHttp, UpdateCheckReportsAvailableWithoutDownloadingPackage) {
    bool package_requested = false;
    LocalHttpServer server([&](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(manifest_for("9.9.9", current_manifest_target(),
                                         "acecode.zip", std::string(64, 'a')),
                            "application/json");
        });
        s.Get("/acecode.zip", [&](const httplib::Request&, httplib::Response& res) {
            package_requested = true;
            res.status = 500;
        });
    });

    auto result = acecode::upgrade::check_for_update(
        upgrade_config_for(server), "0.1.2");

    EXPECT_EQ(result.status, acecode::upgrade::UpdateCheckStatus::UpdateAvailable);
    EXPECT_TRUE(result.update_available());
    EXPECT_EQ(result.latest_version, "9.9.9");
    EXPECT_EQ(result.package_file, "acecode.zip");
    ASSERT_EQ(result.releases.size(), 1u);
    EXPECT_EQ(result.releases[0].version, "9.9.9");
    EXPECT_EQ(result.releases[0].published_at, "2026-07-20T08:00:00Z");
    EXPECT_EQ(result.releases[0].notes, "New update history.");
    EXPECT_FALSE(package_requested);
}

TEST_F(UpgradeHttp, UpdateCheckReportsMissingCompatiblePackage) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(manifest_for(
                "9.9.9", "other-platform", "acecode.zip",
                std::string(64, 'a')), "application/json");
        });
    });

    auto result = acecode::upgrade::check_for_update(
        upgrade_config_for(server), "0.1.2");

    EXPECT_EQ(result.status,
              acecode::upgrade::UpdateCheckStatus::NoCompatiblePackage);
    EXPECT_STREQ(acecode::upgrade::update_check_status_name(result.status),
                 "no_compatible_package");
    EXPECT_FALSE(result.update_available());
    EXPECT_EQ(result.latest_version, "9.9.9");
    EXPECT_EQ(result.target, acecode::upgrade::current_target());
    EXPECT_NE(result.error.find("no compatible update package is published"),
              std::string::npos);
    EXPECT_NE(result.error.find("manifest latest: v9.9.9"),
              std::string::npos);
}

TEST_F(UpgradeHttp, UpdateCheckReportsUpToDate) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(R"({
              "schema_version": 1,
              "latest": "0.1.2",
              "releases": [
                {"version": "0.1.2", "packages": [
                  {"target": ")" + current_manifest_target() +
                  R"(", "file": "acecode.zip", "sha256": ")" +
                  std::string(64, 'a') + R"("}
                ]}
              ]
            })", "application/json");
        });
    });

    auto result = acecode::upgrade::check_for_update(
        upgrade_config_for(server), "0.1.2");

    EXPECT_EQ(result.status, acecode::upgrade::UpdateCheckStatus::UpToDate);
    EXPECT_FALSE(result.update_available());
    ASSERT_EQ(result.releases.size(), 1u);
    EXPECT_EQ(result.releases[0].version, "0.1.2");
    EXPECT_TRUE(result.releases[0].published_at.empty());
    EXPECT_TRUE(result.releases[0].notes.empty());
}

TEST_F(UpgradeHttp, UpdateCheckRejectsInvalidConfigBeforeNetwork) {
    acecode::AppConfig cfg;
    cfg.upgrade.base_url = "ftp://updates.example.test/";

    auto result = acecode::upgrade::check_for_update(cfg, "0.1.2");

    EXPECT_EQ(result.status, acecode::upgrade::UpdateCheckStatus::InvalidConfig);
    EXPECT_FALSE(result.error.empty());
}

TEST_F(UpgradeHttp, UpdateCheckReportsManifestFailure) {
    LocalHttpServer server([](httplib::Server&) {});

    auto result = acecode::upgrade::check_for_update(
        upgrade_config_for(server), "0.1.2");

    EXPECT_EQ(result.status, acecode::upgrade::UpdateCheckStatus::ManifestUnavailable);
    EXPECT_EQ(result.http_status, 404);
    EXPECT_FALSE(result.log_path.empty());
    EXPECT_NE(result.error.find(result.log_path), std::string::npos);
    EXPECT_NE(log_text().find("check_finished"), std::string::npos);
}

TEST_F(UpgradeHttp, CallbackExceptionIsPersistedWithItsPhase) {
    LocalHttpServer server([](httplib::Server&) {});
    std::ostringstream out, err;
    const int code = acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err, false,
        [](const acecode::upgrade::UpgradeProgress&) {
            throw std::runtime_error("test progress callback failed");
        });
    EXPECT_EQ(code, 1);
    EXPECT_NE(err.str().find("test progress callback failed"), std::string::npos);
    EXPECT_NE(log_text().find("test progress callback failed"), std::string::npos);
    EXPECT_NE(log_text().find("\"phase\":\"checking\""), std::string::npos);
}

TEST_F(UpgradeHttp, LogFailureDoesNotChangeSuccessfulCheckOrUpgrade) {
    LocalHttpServer server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(manifest_for("0.1.2", current_manifest_target(),
                "pkg.zip", acecode::sha256_hex("pkg")), "application/json");
        });
    });
    std::filesystem::create_directories(home / ".acecode");
    std::ofstream(home / ".acecode" / "logs") << "blocks log directory";
    const auto result = acecode::upgrade::check_for_update(upgrade_config_for(server), "0.1.2");
    EXPECT_EQ(result.status, acecode::upgrade::UpdateCheckStatus::UpToDate);
    EXPECT_TRUE(result.log_path.empty());
    EXPECT_FALSE(result.log_error.empty());
    std::ostringstream out, err;
    EXPECT_EQ(acecode::upgrade::run_upgrade_command(
        upgrade_config_for(server), "acecode-test", "0.1.2", out, err), 0);
    EXPECT_NE(err.str().find("diagnostics unavailable"), std::string::npos);
}

TEST_F(UpgradeHttp, ServerOverrideNormalizesAndPersistsThroughConfigSave) {
    acecode::AppConfig cfg;
    cfg.upgrade.base_url = "http://old.example.test/updates/";

    std::string error;
    ASSERT_TRUE(acecode::upgrade::apply_upgrade_server_override(
        cfg, " https://updates.example.test/ace ", &error));
    EXPECT_TRUE(error.empty());
    EXPECT_EQ(cfg.upgrade.base_url, "https://updates.example.test/ace/");

    const auto output = std::filesystem::temp_directory_path() /
        ("acecode-upgrade-server-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
         ".json");
    acecode::save_config(cfg, output.string());

    std::ifstream ifs(output);
    ASSERT_TRUE(ifs.is_open());
    auto j = nlohmann::json::parse(ifs);
    EXPECT_EQ(j["upgrade"]["base_url"], "https://updates.example.test/ace/");

    std::error_code ec;
    std::filesystem::remove(output, ec);
}

TEST_F(UpgradeHttp, ServerOverrideRejectsInvalidUrlWithoutChangingConfig) {
    acecode::AppConfig cfg;
    cfg.upgrade.base_url = "http://old.example.test/updates/";

    std::string error;
    EXPECT_FALSE(acecode::upgrade::apply_upgrade_server_override(
        cfg, "ftp://updates.example.test/ace", &error));
    EXPECT_NE(error.find("http or https"), std::string::npos);
    EXPECT_EQ(cfg.upgrade.base_url, "http://old.example.test/updates/");

    error.clear();
    EXPECT_FALSE(acecode::upgrade::apply_upgrade_server_override(cfg, "", &error));
    EXPECT_NE(error.find("http or https"), std::string::npos);
    EXPECT_EQ(cfg.upgrade.base_url, "http://old.example.test/updates/");
}
