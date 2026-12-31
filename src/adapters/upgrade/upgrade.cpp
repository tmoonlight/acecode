#include "upgrade.hpp"

#include "apply.hpp"
#include "check.hpp"
#include "platform/terminal/console.hpp"
#include "platform/install_record.hpp"
#include "platform/package_identity.hpp"
#include "diagnostics.hpp"
#include "executable_version.hpp"
#include "network/http.hpp"
#include "macos_bundle.hpp"
#include "manifest.hpp"
#include "package.hpp"
#ifdef __APPLE__
#include "macos_app_installer.hpp"
#endif
#include "network/proxy_resolver.hpp"
#include "utils/encoding.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace acecode::upgrade {
namespace {

constexpr int kNoUpgradeTimeoutMs = 0;

fs::path unique_update_workspace_dir() {
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    return upgrade_workspace_base_dir() /
           ("acecode_update_" + std::to_string(current_process_id()) + "_" +
            std::to_string(ticks));
}

bool validate_upgrade_settings(const UpgradeConfig& cfg, std::string* error) {
    if (!acecode::is_valid_upgrade_base_url(cfg.base_url)) {
        if (error) *error = "upgrade.base_url must be a non-empty http or https URL";
        return false;
    }
    return true;
}

int report_upgrade_cancelled(std::ostream& err,
                             const fs::path& workspace_dir,
                             DiagnosticLog& diagnostics) {
    if (!workspace_dir.empty()) {
        std::error_code cleanup_error;
        fs::remove_all(workspace_dir, cleanup_error);
        diagnostics.record("cancel_cleanup", {
            {"workspace", path_to_utf8(workspace_dir)},
            {"error_code", cleanup_error.value()},
            {"error", cleanup_error ? ensure_utf8(cleanup_error.message()) : std::string{}},
        });
    }
    err << "acecode upgrade: update cancelled\n";
    return kUpgradeCancelledExitCode;
}

bool is_plain_http(const std::string& url) {
    return normalize_update_base_url(url).rfind("http://", 0) == 0;
}

std::string format_bytes(std::uintmax_t bytes) {
    constexpr const char* units[] = {"B", "KB", "MB", "GB"};
    double value = static_cast<double>(bytes);
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
        value /= 1024.0;
        ++unit;
    }

    std::ostringstream ss;
    if (unit == 0) {
        ss << bytes << " " << units[unit];
    } else {
        ss << std::fixed << std::setprecision(value >= 10.0 ? 1 : 2)
           << value << " " << units[unit];
    }
    return ss.str();
}

class DownloadProgressBar {
public:
    DownloadProgressBar(std::ostream& out,
                        std::optional<std::uintmax_t> total,
                        bool interactive)
        : out_(out), total_(total), interactive_(interactive) {}

    void start() {
        if (interactive_) {
            render(0, true);
        }
    }

    void update(std::uintmax_t bytes) {
        if (interactive_) {
            render(bytes, false);
        }
    }

    void finish(std::uintmax_t bytes) {
        if (interactive_) {
            render(bytes, true);
            out_ << "\n";
        } else {
            out_ << "      Downloaded " << format_bytes(bytes);
            if (total_ && *total_ > 0) {
                out_ << " / " << format_bytes(*total_);
            }
            out_ << "\n";
        }
    }

private:
    void render(std::uintmax_t bytes, bool force) {
        const auto now = std::chrono::steady_clock::now();
        int percent = -1;
        if (total_ && *total_ > 0) {
            const auto capped = (std::min)(bytes, *total_);
            percent = static_cast<int>((capped * 100) / *total_);
        }

        if (!force && rendered_) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - last_render_);
            if (percent >= 0 && percent == last_percent_ && elapsed.count() < 80) {
                return;
            }
            if (percent < 0 && elapsed.count() < 160) {
                return;
            }
        }

        constexpr int width = 34;
        std::ostringstream line;
        line << "\r      ";
        if (total_ && *total_ > 0) {
            const auto capped = (std::min)(bytes, *total_);
            const int filled = static_cast<int>((capped * width) / *total_);
            line << "["
                 << std::string(static_cast<size_t>(filled), '#')
                 << std::string(static_cast<size_t>(width - filled), '-')
                 << "] " << std::setw(3) << percent << "%  "
                 << format_bytes(bytes) << " / " << format_bytes(*total_);
        } else {
            line << "Downloaded " << format_bytes(bytes);
        }

        const std::string text = line.str();
        out_ << text;
        if (last_line_len_ > text.size()) {
            out_ << std::string(last_line_len_ - text.size(), ' ');
        }
        out_ << std::flush;
        last_line_len_ = text.size();
        last_percent_ = percent;
        last_render_ = now;
        rendered_ = true;
    }

    std::ostream& out_;
    std::optional<std::uintmax_t> total_;
    bool interactive_ = false;
    bool rendered_ = false;
    int last_percent_ = -1;
    size_t last_line_len_ = 0;
    std::chrono::steady_clock::time_point last_render_{};
};

} // namespace

fs::path upgrade_workspace_base_dir() {
    return acecode::path_from_utf8(acecode::get_acecode_dir()) / "updates";
}

bool apply_upgrade_server_override(AppConfig& config,
                                   const std::string& server,
                                   std::string* error) {
    const std::string normalized = acecode::normalize_upgrade_base_url(server);
    if (!acecode::is_valid_upgrade_base_url(normalized)) {
        if (error) *error = "upgrade server must be a non-empty http or https URL";
        return false;
    }

    config.upgrade.base_url = normalized;
    return true;
}

const char* upgrade_phase_name(UpgradePhase phase) {
    switch (phase) {
        case UpgradePhase::Checking: return "checking";
        case UpgradePhase::Downloading: return "downloading";
        case UpgradePhase::Verifying: return "verifying";
        case UpgradePhase::Extracting: return "extracting";
        case UpgradePhase::Installing: return "installing";
        case UpgradePhase::Complete: return "complete";
    }
    return "checking";
}

const char* update_check_status_name(UpdateCheckStatus status) {
    switch (status) {
        case UpdateCheckStatus::UpdateAvailable: return "available";
        case UpdateCheckStatus::UpToDate: return "up_to_date";
        case UpdateCheckStatus::StoreManaged: return "store_managed";
        case UpdateCheckStatus::NoCompatiblePackage: return "no_compatible_package";
        case UpdateCheckStatus::InvalidConfig: return "invalid_config";
        case UpdateCheckStatus::UnsupportedTarget: return "unsupported_target";
        case UpdateCheckStatus::ManifestUnavailable: return "manifest_unavailable";
        case UpdateCheckStatus::ManifestInvalid: return "manifest_invalid";
    }
    return "unknown";
}

static UpdateCheckResult check_for_update_impl(const AppConfig& config,
                                               const std::string& current_version,
                                               DiagnosticLog& diagnostics) {
    UpdateCheckResult result;
    result.current_version = current_version;
    result.target = current_target();
    if (has_windows_package_identity()) {
        result.status = UpdateCheckStatus::StoreManaged;
        return result;
    }
    diagnostics.phase("checking", {{"current_version", current_version},
                                   {"target", result.target},
                                   {"base_url", config.upgrade.base_url}});

    std::string cfg_error;
    if (!validate_upgrade_settings(config.upgrade, &cfg_error)) {
        result.status = UpdateCheckStatus::InvalidConfig;
        result.error = std::move(cfg_error);
        return result;
    }

    if (result.target.find("unknown") != std::string::npos) {
        result.status = UpdateCheckStatus::UnsupportedTarget;
        result.error = "unsupported platform target: " + result.target;
        return result;
    }

    const std::string base_url = normalize_update_base_url(config.upgrade.base_url);
    result.manifest_url = manifest_url(base_url);
    diagnostics.record("manifest_request", {{"url", result.manifest_url},
                                             {"timeout_ms", kNoUpgradeTimeoutMs}});

    HttpTextResult manifest_resp = fetch_text(result.manifest_url,
                                              kNoUpgradeTimeoutMs);
    result.http_status = manifest_resp.status_code;
    diagnostics.record("manifest_response", {{"http_status", manifest_resp.status_code},
        {"transport_code", manifest_resp.transport_code},
        {"bytes", manifest_resp.body.size()}, {"error", manifest_resp.error}});
    if (!manifest_resp.error.empty()) {
        result.status = UpdateCheckStatus::ManifestUnavailable;
        result.error = manifest_resp.error;
        return result;
    }
    if (manifest_resp.status_code != 200) {
        result.status = UpdateCheckStatus::ManifestUnavailable;
        result.error = "manifest request returned HTTP " +
                       std::to_string(manifest_resp.status_code);
        return result;
    }

    std::string parse_error;
    auto parsed_manifest = parse_update_manifest(manifest_resp.body, &parse_error);
    if (!parsed_manifest) {
        result.status = UpdateCheckStatus::ManifestInvalid;
        result.error = parse_error;
        return result;
    }

    SelectionResult selection = select_update_package(
        *parsed_manifest, current_version,
        manifest_target_for_platform(result.target));
    if (selection.status == SelectionStatus::InvalidManifest) {
        result.status = UpdateCheckStatus::ManifestInvalid;
        result.error = selection.error;
        return result;
    }
    result.releases.reserve(parsed_manifest->releases.size());
    const std::string package_target = manifest_target_for_platform(result.target);
    for (const auto& release : parsed_manifest->releases) {
        const auto rollback_package =
            rollback_package_for_release(release, current_version, package_target);
        result.releases.push_back(UpdateReleaseSummary{
            release.version,
            release.published_at,
            release.notes,
            rollback_package.has_value(),
            rollback_package ? rollback_package->size : std::nullopt,
        });
    }
    result.latest_version = parsed_manifest->latest;
    if (selection.status == SelectionStatus::NoCompatiblePackage) {
        result.status = UpdateCheckStatus::NoCompatiblePackage;
        result.error = "no compatible update package is published for " +
                       result.target + " (manifest latest: v" +
                       parsed_manifest->latest + ")";
        return result;
    }
    if (selection.status == SelectionStatus::UpToDate) {
        result.status = UpdateCheckStatus::UpToDate;
        return result;
    }
    if (!selection.selected) {
        result.status = UpdateCheckStatus::ManifestInvalid;
        result.error = "update package selection returned no package";
        return result;
    }

    result.status = UpdateCheckStatus::UpdateAvailable;
    result.latest_version = selection.selected->version;
    result.package_file = selection.selected->package.file;
    result.package_url = resolve_package_url(base_url, result.package_file);
    result.package_size = selection.selected->package.size;
    return result;
}

UpdateCheckResult check_for_update(const AppConfig& config,
                                   const std::string& current_version,
                                   DiagnosticLog* diagnostics) {
    const auto owned_log = diagnostics ? nullptr : std::make_unique<DiagnosticLog>("check");
    auto& log = diagnostics ? *diagnostics : *owned_log;
    UpdateCheckResult result;
    try {
        result = check_for_update_impl(config, current_version, log);
    } catch (const std::exception& e) {
        result.current_version = current_version;
        result.error = std::string("update check exception: ") + ensure_utf8(e.what());
    } catch (...) {
        result.current_version = current_version;
        result.error = "unknown update check exception";
    }
    log.record("check_finished", {{"status", update_check_status_name(result.status)},
        {"current_version", current_version}, {"target_version", result.latest_version},
        {"package", result.package_file}, {"error", result.error}});
    result.log_path = log.path();
    result.log_error = log.error();
    if (!result.error.empty()) result.error = log.with_location(result.error);
    return result;
}

static int run_upgrade_command_impl(const AppConfig& config,
                        const std::string& argv0,
                        const std::string& current_version,
                        std::ostream& out,
                        std::ostream& err,
                        bool force,
                        UpgradeProgressCallback progress_callback,
                        UpgradeCancelCheck cancel_check,
                        DiagnosticLog& diagnostics,
                        const std::string& rollback_version) {
    const bool rollback = !rollback_version.empty();
    UpgradeProgress progress_state;
    progress_state.current_version = current_version;
    progress_state.log_path = diagnostics.path();
    auto last_logged_phase = UpgradePhase::Checking;
    auto last_download_log = std::chrono::steady_clock::now();
    auto publish_progress = [&]() {
        if (progress_state.phase != last_logged_phase) {
            diagnostics.phase(upgrade_phase_name(progress_state.phase), {
                {"current_version", progress_state.current_version},
                {"target_version", progress_state.target_version},
                {"bytes_downloaded", progress_state.bytes_downloaded},
            });
            last_logged_phase = progress_state.phase;
            last_download_log = std::chrono::steady_clock::now();
        } else if (progress_state.phase == UpgradePhase::Downloading &&
                   std::chrono::steady_clock::now() - last_download_log >= std::chrono::seconds(5)) {
            diagnostics.record("download_progress", {{"bytes_downloaded", progress_state.bytes_downloaded}});
            last_download_log = std::chrono::steady_clock::now();
        }
        if (progress_callback) progress_callback(progress_state);
    };
    auto cancellation_requested = [&]() {
        return cancel_check && cancel_check();
    };

    auto cancelled = [&](const fs::path& workspace = fs::path{}) {
        return report_upgrade_cancelled(err, workspace, diagnostics);
    };
    diagnostics.phase("checking", {{"current_version", current_version},
                                   {"target", current_target()},
                                   {"base_url", config.upgrade.base_url}, {"force", force},
                                   {"rollback_version", rollback_version}});
    if (cancellation_requested()) return cancelled();

    std::string cfg_error;
    if (!validate_upgrade_settings(config.upgrade, &cfg_error)) {
        err << "acecode upgrade: " << cfg_error << "\n";
        return 64;
    }

    const std::string target = current_target();
    if (target.find("unknown") != std::string::npos) {
        err << "acecode upgrade: unsupported platform target: " << target << "\n";
        return 1;
    }

    // 本进程第一次安装时记下自己的位置:装完后正在运行的程序已被挪进备份目录,Linux 的
    // /proc/self/exe 会跟过去,再装更新的版本就会装进备份目录。
    static const fs::path current_exe = current_executable_path(argv0);
    diagnostics.record("installation_location", {{"executable", path_to_utf8(current_exe)},
        {"install_dir", path_to_utf8(current_exe.parent_path())},
        {"proxy_mode", config.network.proxy_mode}});
#ifdef __APPLE__
    const auto installed_app_bundle =
        macos_app_bundle_from_executable(current_exe);
    // 安装位置不满足自更新条件(App Translocation 临时位置、嵌在别的 .app 里等)
    // 时在拉清单、下载之前就拒绝:以前这道检查在 preflight 里,要等 38 MB 下载
    // 并校验完才报错,用户每次点更新都白下一遍(wuzq 反馈)。与 preflight 用同一个
    // 判定函数,口径一致。
    if (installed_app_bundle) {
        std::string location_error;
        if (!macos_app_install_path_is_safe(*installed_app_bundle, &location_error)) {
            diagnostics.record("macos_install_location_rejected",
                {{"installed_bundle", path_to_utf8(*installed_app_bundle)}});
            err << "acecode upgrade: " << location_error << "\n"
                << "Move ACECode.app into /Applications (or ~/Applications), open it "
                   "from there, then check for updates again.\n";
            return 1;
        }
    }
#endif

    network::proxy_resolver().init(config.network);

    const std::string base_url = normalize_update_base_url(config.upgrade.base_url);
    const std::string manifest = manifest_url(base_url);

    out << styled(out, ConsoleStyle::Bold, "ACECode Update") << "\n"
        << "  Current : v" << current_version << "\n"
        << "  Platform: " << target << "\n"
        << "  Manifest: " << manifest << "\n";
    if (rollback) {
        out << "  Mode    : " << styled(out, ConsoleStyle::Yellow, "rollback")
            << " to v" << rollback_version << "\n";
    } else if (force) {
        out << "  Mode    : " << styled(out, ConsoleStyle::Yellow, "force") << "\n";
    }
    if (is_plain_http(base_url)) {
        out << "  " << styled(out, ConsoleStyle::Yellow, "Warning")
            << " : update service uses plain HTTP; downloads are not encrypted.\n";
    }

    progress_state.phase = UpgradePhase::Checking;
    publish_progress();
    out << "\n" << styled(out, ConsoleStyle::Cyan, "[1/4] Checking update manifest...") << "\n";
    diagnostics.record("manifest_request", {{"url", manifest}, {"timeout_ms", kNoUpgradeTimeoutMs}});
    HttpTextResult manifest_resp = fetch_text(
        manifest, kNoUpgradeTimeoutMs, cancel_check);
    diagnostics.record("manifest_response", {{"http_status", manifest_resp.status_code},
        {"transport_code", manifest_resp.transport_code}, {"bytes", manifest_resp.body.size()},
        {"cancelled", manifest_resp.cancelled}, {"error", manifest_resp.error}});
    if (manifest_resp.cancelled || cancellation_requested()) {
        return cancelled();
    }
    if (!manifest_resp.error.empty()) {
        err << "acecode upgrade: failed to fetch manifest " << manifest
            << ": " << manifest_resp.error << "\n";
        return 1;
    }
    if (manifest_resp.status_code == 404) {
        err << "acecode upgrade: update manifest not found: " << manifest << "\n";
        return 1;
    }
    if (manifest_resp.status_code != 200) {
        err << "acecode upgrade: manifest request returned HTTP "
            << manifest_resp.status_code << ": " << manifest << "\n";
        return 1;
    }

    std::string parse_error;
    auto parsed_manifest = parse_update_manifest(manifest_resp.body, &parse_error);
    if (!parsed_manifest) {
        err << "acecode upgrade: invalid update manifest: " << parse_error << "\n";
        return 1;
    }

    SelectionResult selection = rollback
        ? select_rollback_package(*parsed_manifest, current_version, rollback_version,
                                  manifest_target_for_platform(target))
        : select_update_package(*parsed_manifest, current_version,
                                manifest_target_for_platform(target), force);
    if (selection.status == SelectionStatus::InvalidManifest) {
        err << "acecode upgrade: invalid update manifest: " << selection.error << "\n";
        return 1;
    }
    if (rollback && selection.status != SelectionStatus::UpdateAvailable) {
        err << "acecode upgrade: " << selection.error << "\n";
        return 1;
    }
    if (selection.status == SelectionStatus::NoCompatiblePackage) {
        err << "acecode upgrade: no compatible update package is published for "
            << target << ".\n"
            << "Manifest latest: v" << parsed_manifest->latest << "\n"
            << "Package target : " << manifest_target_for_platform(target) << "\n";
        return 1;
    }
    if (selection.status == SelectionStatus::UpToDate) {
        out << "\n" << styled(out, ConsoleStyle::Green, "ACECode is already up to date")
            << " (v" << current_version << ").\n";
        return 0;
    }
    if (!selection.selected) {
        err << "acecode upgrade: package selection returned no package\n";
        return 1;
    }
    if (cancellation_requested()) return cancelled();

    const auto& selected = *selection.selected;
    progress_state.target_version = selected.version;
    const std::string package_url = resolve_package_url(base_url, selected.package.file);
    diagnostics.record("package_selected", {{"target_version", selected.version},
        {"rollback", rollback},
        {"package_url", package_url}, {"expected_sha256", selected.package.sha256},
        {"expected_bytes", selected.package.size ? nlohmann::json(*selected.package.size) : nlohmann::json(nullptr)}});
    out << "\n"
        << styled(out, ConsoleStyle::Cyan,
                  std::string("[2/4] ") + (rollback ? "Rollback package selected"
                                           : force ? "Package selected" : "Update available"))
        << "\n"
        << "  Current : v" << current_version << "\n"
        << (force || rollback ? "  Target  : v" : "  Latest  : v") << selected.version << "\n"
        << "  Package : " << selected.package.file << "\n";
    if (force) {
        out << "  Force   : " << styled(out, ConsoleStyle::Yellow, "enabled") << "\n";
    }
    if (selected.package.size && *selected.package.size > 0) {
        out << "  Size    : " << format_bytes(*selected.package.size) << "\n";
    }

    fs::path workspace_dir = unique_update_workspace_dir();
    fs::path package_path = workspace_dir / selected.package.file;
    fs::path staging_dir = workspace_dir / "staging";
    fs::path backup_dir = workspace_dir / "backup";
    diagnostics.record("workspace", {{"workspace", path_to_utf8(workspace_dir)},
        {"package", path_to_utf8(package_path)}, {"staging", path_to_utf8(staging_dir)},
        {"backup", path_to_utf8(backup_dir)}});
    std::error_code ec;
    fs::create_directories(package_path.parent_path(), ec);
    if (ec) {
        // 错误流会成为 GUI 任务的 job.error;MSVC 的 ec.message() 走 ANSI 代码页
        // (中文 Windows 为 GBK),先单独转 UTF-8,路径同理一律 path_to_utf8。
        err << "acecode upgrade: failed to create update workspace: "
            << ensure_utf8(ec.message()) << "\n";
        return 1;
    }

    out << "\n" << styled(out, ConsoleStyle::Cyan, "[3/4] Downloading package") << "\n"
        << "  URL     : " << package_url << "\n";
    progress_state.phase = UpgradePhase::Downloading;
    progress_state.bytes_downloaded = 0;
    progress_state.bytes_total = selected.package.size;
    publish_progress();
    DownloadProgressBar progress_bar(out, selected.package.size, stream_is_interactive_terminal(out));
    progress_bar.start();
    DownloadResult dl = download_to_file(
        package_url, package_path, kNoUpgradeTimeoutMs,
        [&](const DownloadProgress& p) {
            progress_bar.update(p.bytes_written);
            progress_state.bytes_downloaded = p.bytes_written;
            publish_progress();
        },
        cancel_check);
    progress_bar.finish(dl.bytes_written);
    diagnostics.record("download_finished", {{"http_status", dl.status_code},
        {"transport_code", dl.transport_code}, {"bytes_downloaded", dl.bytes_written},
        {"cancelled", dl.cancelled}, {"error", dl.error}});
    if (dl.cancelled || cancellation_requested()) {
        return cancelled(workspace_dir);
    }
    if (!dl.error.empty()) {
        err << "acecode upgrade: failed to download package: " << dl.error << "\n";
        return 1;
    }
    if (dl.status_code < 200 || dl.status_code >= 300) {
        err << "acecode upgrade: package request returned HTTP "
            << dl.status_code << ": " << package_url << "\n";
        return 1;
    }
    if (selected.package.size && dl.bytes_written != *selected.package.size) {
        err << "acecode upgrade: package size mismatch; expected "
            << *selected.package.size << " bytes, got " << dl.bytes_written << "\n";
        return 1;
    }

    progress_state.phase = UpgradePhase::Verifying;
    progress_state.bytes_downloaded = dl.bytes_written;
    publish_progress();
    out << "\n" << styled(out, ConsoleStyle::Cyan, "[4/4] Verifying and installing")
        << "\n";
    std::string sha_error;
    const std::string actual_sha = acecode::sha256_file_hex(package_path, &sha_error);
    diagnostics.record("checksum", {{"expected_sha256", selected.package.sha256},
        {"actual_sha256", actual_sha}, {"error", sha_error}});
    if (actual_sha.empty()) {
        err << "acecode upgrade: " << sha_error << "\n";
        return 1;
    }
    if (actual_sha != selected.package.sha256) {
        err << "acecode upgrade: checksum mismatch for " << selected.package.file << "\n"
            << "expected: " << selected.package.sha256 << "\n"
            << "actual:   " << actual_sha << "\n";
        return 1;
    }
    if (cancellation_requested()) {
        return cancelled(workspace_dir);
    }
    out << "  Checksum: " << styled(out, ConsoleStyle::Green, "OK") << "\n";

    progress_state.phase = UpgradePhase::Extracting;
    publish_progress();
    out << "  Extract : package\n";
    std::string extract_error;
    if (!extract_zip_to_staging(package_path, staging_dir, &extract_error)) {
        err << "acecode upgrade: invalid package: " << extract_error << "\n";
        return 1;
    }
    if (cancellation_requested()) {
        return cancelled(workspace_dir);
    }
    std::string stage_error;
#ifdef __APPLE__
    std::optional<fs::path> staged_app_bundle;
    if (installed_app_bundle) {
        staged_app_bundle = find_staged_macos_app_bundle(staging_dir, &stage_error);
        if (!staged_app_bundle) {
            err << "acecode upgrade: invalid macOS application package: "
                << stage_error << "\n";
            return 1;
        }
        diagnostics.record("macos_signature_preflight", {
            {"installed_bundle", path_to_utf8(*installed_app_bundle)},
            {"staged_bundle", path_to_utf8(*staged_app_bundle)}});
        if (!preflight_macos_app_update(*installed_app_bundle,
                                        *staged_app_bundle,
                                        selected.version,
                                        &stage_error)) {
            err << "acecode upgrade: untrusted macOS application package: "
                << stage_error << "\n";
            return 1;
        }
        if (!verify_executable_version(
                *staged_app_bundle / "Contents" / "MacOS" / "acecode-daemon",
                selected.version, &stage_error)) {
            err << "acecode upgrade: invalid macOS executable: " << stage_error << "\n";
            return 1;
        }
    } else
#endif
    if (!validate_staged_package(staging_dir, target, &stage_error)) {
        err << "acecode upgrade: invalid package: " << stage_error << "\n";
        return 1;
    }
    if (cancellation_requested()) {
        return cancelled(workspace_dir);
    }
    out << "  Package : " << styled(out, ConsoleStyle::Green, "OK") << "\n";

    fs::path install_dir = current_exe.parent_path();
    progress_state.phase = UpgradePhase::Installing;
    publish_progress();
    if (cancellation_requested()) {
        return cancelled(workspace_dir);
    }
    out << "  Install : applying update\n";
    std::string apply_error;
#ifdef __APPLE__
    if (installed_app_bundle) {
        fs::path app_backup;
        if (!install_macos_app_update(*installed_app_bundle,
                                      *staged_app_bundle,
                                      selected.version,
                                      &app_backup,
                                      &apply_error, &diagnostics)) {
            err << "acecode upgrade: failed to apply macOS application update: "
                << apply_error << "\n";
            return 1;
        }
        backup_dir = std::move(app_backup);
    } else
#endif
    if (!apply_staged_update(staging_dir, install_dir, backup_dir,
                             target, &apply_error, &diagnostics, selected.version)) {
        err << "acecode upgrade: failed to apply update: " << apply_error << "\n"
            << "Backup directory: " << path_to_utf8(backup_dir) << "\n";
        return 1;
    }
    // 由安装程序装的副本:让「设置 > 应用」里的版本跟上新文件。便携目录没有安装记录,这里是空操作。
    if (install_record::refresh_installed_version(install_dir, selected.version)) {
        diagnostics.record("install_record_refreshed", {{"version", selected.version}});
    }

    progress_state.phase = UpgradePhase::Complete;
    progress_state.backup_dir = path_to_utf8(backup_dir);
    diagnostics.record("installation_finished", {{"backup", path_to_utf8(backup_dir)},
                                                {"target_version", selected.version}});
    publish_progress();
    out << "  Install : " << styled(out, ConsoleStyle::Green, "OK") << "\n\n"
        << styled(out, ConsoleStyle::Green, "ACECode update applied successfully.") << "\n"
        << "  Version : v" << selected.version << "\n"
        << "  Backup  : " << path_to_utf8(backup_dir) << "\n";
    return 0;
}

int run_upgrade_command(const AppConfig& config,
                        const std::string& argv0,
                        const std::string& current_version,
                        std::ostream& out,
                        std::ostream& err,
                        bool force,
                        UpgradeProgressCallback progress_callback,
                        UpgradeCancelCheck cancel_check,
                        DiagnosticLog* diagnostics,
                        const std::string& rollback_version) {
    if (has_windows_package_identity()) {
        err << "ACECode is installed as a Windows package. "
               "Get updates from Microsoft Store > Library. "
               "Self-upgrade is unavailable for this installation.\n";
        return 1;
    }
    const auto owned_log = diagnostics ? nullptr : std::make_unique<DiagnosticLog>("upgrade");
    auto& log = diagnostics ? *diagnostics : *owned_log;
    if (!log.path().empty()) out << "Upgrade log: " << log.path() << "\n";
    std::ostringstream errors;
    int code = 1;
    try {
        code = run_upgrade_command_impl(config, argv0, current_version, out, errors,
            force, std::move(progress_callback), std::move(cancel_check), log, rollback_version);
    } catch (const std::exception& e) {
        errors << "acecode upgrade: exception: " << ensure_utf8(e.what()) << "\n";
    } catch (...) {
        errors << "acecode upgrade: unknown exception\n";
    }
    log.record("upgrade_finished", {{"exit_code", code},
        {"outcome", code == 0 ? "succeeded" : code == kUpgradeCancelledExitCode ? "cancelled" : "failed"},
        {"error", errors.str()}});
    if (code != 0) {
        err << log.with_location(errors.str()) << "\n";
    } else if (!log.error().empty()) {
        err << "Upgrade diagnostics unavailable or incomplete: " << log.error() << "\n";
    }
    return code;
}

} // namespace acecode::upgrade
