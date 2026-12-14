#include "feedback_upload.hpp"

#include "config/config.hpp"
#include "platform/package_identity.hpp"
#include "network/proxy_resolver.hpp"
#include "session/session_storage.hpp"
#include "session/session_trajectory.hpp"
#include "session/session_trajectory_reader.hpp"
#include "upgrade/manifest.hpp"
#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <sstream>
#include <system_error>
#include <utility>
#include <vector>

#include <cpr/cpr.h>
#include <zip.h>

namespace fs = std::filesystem;

namespace acecode::feedback {

namespace {

std::string zip_error_from_code(int code) {
    zip_error_t ze;
    zip_error_init_with_code(&ze, code);
    std::string message = zip_error_strerror(&ze);
    zip_error_fini(&ze);
    return message;
}

bool add_buffer_entry(zip_t* archive,
                      const std::string& entry_name,
                      const std::string& content,
                      std::string* error) {
    zip_source_t* source = zip_source_buffer(
        archive, content.data(), static_cast<zip_uint64_t>(content.size()), 0);
    if (!source) {
        if (error) *error = "failed to create zip source for " + entry_name;
        return false;
    }
    if (zip_file_add(archive, entry_name.c_str(), source,
                     ZIP_FL_OVERWRITE | ZIP_FL_ENC_UTF_8) < 0) {
        if (error) *error = "failed to add zip entry " + entry_name + ": " +
                            zip_strerror(archive);
        zip_source_free(source);
        return false;
    }
    return true;
}

zip_source_t* source_from_file(zip_t* archive, const fs::path& path) {
#ifdef _WIN32
    return zip_source_win32w(archive, path.native().c_str(), 0, -1);
#else
    const std::string encoded = path_to_utf8(path);
    return zip_source_file(archive, encoded.c_str(), 0, -1);
#endif
}

bool add_file_entry(zip_t* archive,
                    const std::string& entry_name,
                    const fs::path& path,
                    std::string* error) {
    zip_source_t* source = source_from_file(archive, path);
    if (!source) {
        if (error) *error = "failed to create zip source for " + path_to_utf8(path);
        return false;
    }
    if (zip_file_add(archive, entry_name.c_str(), source,
                     ZIP_FL_OVERWRITE | ZIP_FL_ENC_UTF_8) < 0) {
        if (error) *error = "failed to add zip entry " + entry_name + ": " +
                            zip_strerror(archive);
        zip_source_free(source);
        return false;
    }
    return true;
}

std::string filename_timestamp_from_created_at(const std::string& created_at) {
    std::string digits;
    digits.reserve(14);
    for (char ch : created_at) {
        if (std::isdigit(static_cast<unsigned char>(ch)) != 0) {
            digits.push_back(ch);
            if (digits.size() == 14) break;
        }
    }
    if (digits.size() >= 14) {
        return digits.substr(0, 8) + "_" + digits.substr(8, 6);
    }

    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y%m%d_%H%M%S");
    return oss.str();
}

bool read_tail(const fs::path& path,
               std::size_t max_bytes,
               std::string* out,
               std::size_t* bytes_read) {
    if (out) out->clear();
    if (bytes_read) *bytes_read = 0;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return false;

    const auto size = fs::file_size(path, ec);
    if (ec) return false;

    const std::uintmax_t wanted =
        max_bytes == 0 ? 0 : std::min<std::uintmax_t>(size, max_bytes);
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;

    if (wanted < size) {
        ifs.seekg(static_cast<std::streamoff>(size - wanted), std::ios::beg);
    }
    std::string data(static_cast<std::size_t>(wanted), '\0');
    if (wanted > 0) {
        ifs.read(data.data(), static_cast<std::streamsize>(wanted));
        data.resize(static_cast<std::size_t>(ifs.gcount()));
    }
    if (out) *out = std::move(data);
    if (bytes_read && out) *bytes_read = out->size();
    return true;
}

std::string default_output_dir() {
    std::error_code ec;
    fs::path dir = fs::temp_directory_path(ec);
    if (ec) dir = fs::current_path(ec);
    if (dir.empty()) dir = ".";
    return path_to_utf8(dir / "acecode_feedback");
}

std::string trim_ascii_whitespace(std::string value) {
    auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!value.empty() && is_space(static_cast<unsigned char>(value.front()))) {
        value.erase(value.begin());
    }
    while (!value.empty() && is_space(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

std::string first_non_empty_env(std::initializer_list<const char*> names) {
    for (const char* name : names) {
        std::string value = trim_ascii_whitespace(getenv_utf8(name));
        if (!value.empty()) return value;
    }
    return {};
}

std::string current_computer_name() {
#ifdef _WIN32
    return first_non_empty_env({"COMPUTERNAME", "HOSTNAME"});
#else
    return first_non_empty_env({"HOSTNAME", "COMPUTERNAME"});
#endif
}

std::string current_login_name() {
#ifdef _WIN32
    return first_non_empty_env({"USERNAME", "USER", "LOGNAME"});
#else
    return first_non_empty_env({"USER", "LOGNAME", "USERNAME"});
#endif
}

void append_filename_component(std::string& out, const std::string& value) {
    const std::string trimmed = trim_ascii_whitespace(value);
    if (trimmed.empty()) return;
    out.push_back('_');
    out += sanitize_feedback_filename_component(trimmed);
}

bool is_rotated_log_filename(const fs::path& path, const std::string& base_name) {
    const std::string name = path.filename().string();
    const std::string old_prefix = base_name + "-";
    std::string new_prefix = base_name + "_";
    std::replace(new_prefix.begin(), new_prefix.end(), '-', '_');
    return (name.rfind(old_prefix, 0) == 0 || name.rfind(new_prefix, 0) == 0) &&
           name.size() > old_prefix.size() + std::string(".log").size() &&
           name.substr(name.size() - 4) == ".log";
}

std::string default_log_entry_name(const fs::path& path) {
    return "logs/" +
           sanitize_feedback_filename_component(path.filename().string()) +
           ".tail.txt";
}

std::string unique_entry_name(const std::string& desired,
                              std::vector<std::string>& used) {
    std::string candidate = desired;
    int suffix = 2;
    while (std::find(used.begin(), used.end(), candidate) != used.end()) {
        candidate = desired + "." + std::to_string(suffix++);
    }
    used.push_back(candidate);
    return candidate;
}

} // namespace

std::string sanitize_feedback_filename_component(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    const char* hex = "0123456789abcdef";
    for (char ch : value) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) != 0 || ch == '_' || ch == '.') {
            out.push_back(ch);
        } else if (c >= 0x80) {
            out.push_back('x');
            out.push_back(hex[(c >> 4) & 0x0F]);
            out.push_back(hex[c & 0x0F]);
        } else {
            out.push_back('_');
        }
    }
    while (!out.empty() && (out.front() == '.' || out.front() == '_')) {
        out.erase(out.begin());
    }
    if (out.empty()) out = "session";
    if (out.size() > 80) out.resize(80);
    return out;
}

std::string make_feedback_package_filename(const std::string& session_id,
                                           const std::string& created_at,
                                           const std::string& platform,
                                           const std::string& computer_name,
                                           const std::string& login_name) {
    std::string filename = "acecode_feedback_" +
        sanitize_feedback_filename_component(session_id) + "_" +
        filename_timestamp_from_created_at(created_at);
    append_filename_component(filename, platform);
    append_filename_component(filename, computer_name);
    append_filename_component(filename, login_name);
    filename += ".zip";
    return filename;
}

std::optional<fs::path> latest_rotated_log_path(const fs::path& logs_dir,
                                                const std::string& base_name) {
    std::error_code ec;
    if (base_name.empty()) return std::nullopt;
    if (!fs::is_directory(logs_dir, ec)) return std::nullopt;

    std::optional<fs::path> best;
    fs::file_time_type best_time{};
    for (const auto& entry : fs::directory_iterator(logs_dir, ec)) {
        if (ec) break;
        std::error_code stat_ec;
        if (!entry.is_regular_file(stat_ec) || stat_ec) continue;
        const auto path = entry.path();
        if (!is_rotated_log_filename(path, base_name)) continue;
        const auto modified = entry.last_write_time(stat_ec);
        if (stat_ec) continue;
        if (!best || modified > best_time) {
            best = path;
            best_time = modified;
        }
    }
    return best;
}

std::optional<fs::path> latest_desktop_log_path(const fs::path& logs_dir) {
    return latest_rotated_log_path(logs_dir, "desktop");
}

namespace {

std::vector<FeedbackLogSource> collect_surface_runtime_log_sources(
    const fs::path& logs_dir,
    const std::pair<const char*, const char*>* wanted,
    std::size_t wanted_count) {
    std::vector<FeedbackLogSource> sources;
    for (std::size_t i = 0; i < wanted_count; ++i) {
        const auto& [base, entry_name] = wanted[i];
        if (auto path = latest_rotated_log_path(logs_dir, base)) {
            FeedbackLogSource source;
            source.path = *path;
            source.entry_name = entry_name;
            sources.push_back(std::move(source));
        }
    }
    return sources;
}

} // namespace

std::vector<FeedbackLogSource> collect_runtime_log_sources(const fs::path& logs_dir) {
    // entry 名固定,不随日志文件的日期后缀变化 —— 服务端按名取用。
    const std::pair<const char*, const char*> wanted[] = {
        {"desktop", "logs/desktop.log.tail.txt"},
        {"daemon", "logs/daemon.log.tail.txt"},
    };
    return collect_surface_runtime_log_sources(
        logs_dir, wanted, sizeof(wanted) / sizeof(wanted[0]));
}

std::vector<FeedbackLogSource> collect_tui_runtime_log_sources(const fs::path& logs_dir) {
    const std::pair<const char*, const char*> wanted[] = {
        {"tui", "logs/tui.log.tail.txt"},
        {"daemon", "logs/daemon.log.tail.txt"},
    };
    return collect_surface_runtime_log_sources(
        logs_dir, wanted, sizeof(wanted) / sizeof(wanted[0]));
}

std::optional<FeedbackLogBundle> collect_recent_upgrade_log_bundle(
    const fs::path& logs_dir, std::chrono::hours window) {
    std::error_code ec;
    if (!fs::is_directory(logs_dir, ec)) return std::nullopt;

    const auto cutoff = fs::file_time_type::clock::now() - window;
    std::vector<std::pair<fs::file_time_type, fs::path>> recent;
    for (const auto& entry : fs::directory_iterator(logs_dir, ec)) {
        if (ec) break;
        std::error_code stat_ec;
        if (!entry.is_regular_file(stat_ec) || stat_ec) continue;
        const auto path = entry.path();
        if (!is_rotated_log_filename(path, "upgrade")) continue;
        const auto modified = entry.last_write_time(stat_ec);
        if (stat_ec || modified < cutoff) continue;
        recent.emplace_back(modified, path);
    }
    if (recent.empty()) return std::nullopt;

    // 从旧到新:合并后就是一条时间线,超限时最老的先被裁掉。修改时间相同按文件名
    // 定序,让结果与目录枚举顺序无关。
    std::sort(recent.begin(), recent.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second.filename() < b.second.filename();
    });

    FeedbackLogBundle bundle;
    bundle.entry_name = "logs/upgrade.log.tail.txt";
    bundle.paths.reserve(recent.size());
    for (auto& [modified, path] : recent) {
        (void)modified;
        bundle.paths.push_back(std::move(path));
    }
    return bundle;
}

fs::path session_trajectory_path_for(const fs::path& session_jsonl_path,
                                     const std::string& session_id) {
    if (session_jsonl_path.empty() || session_id.empty()) return {};
    const std::string path = SessionTrajectoryStorage::file_path(
        path_to_utf8(session_jsonl_path.parent_path()), session_id);
    return path.empty() ? fs::path{} : path_from_utf8(path);
}

FeedbackPackageResult build_feedback_package(const FeedbackPackageRequest& request) {
    FeedbackPackageResult result;
    const bool has_session = !request.session_id.empty() ||
                             !request.session_jsonl_path.empty();
    if (has_session && request.session_id.empty()) {
        result.error = "missing session id";
        return result;
    }
    if (has_session && request.session_jsonl_path.empty()) {
        result.error = "missing session JSONL path";
        return result;
    }
    std::error_code ec;
    if (has_session && !fs::is_regular_file(request.session_jsonl_path, ec)) {
        result.error = "session JSONL file not found: " +
                       path_to_utf8(request.session_jsonl_path);
        return result;
    }

    const std::string created_at = request.created_at.empty()
        ? SessionStorage::now_iso8601()
        : request.created_at;
    const std::string platform = request.platform.empty()
        ? upgrade::current_target()
        : request.platform;
    const std::string computer_name = request.computer_name.empty()
        ? current_computer_name()
        : request.computer_name;
    const std::string login_name = request.login_name.empty()
        ? current_login_name()
        : request.login_name;
    const std::string package_id = !request.session_id.empty()
        ? request.session_id
        : (!request.source.empty() ? request.source : "diagnostics");
    const std::string package_filename =
        make_feedback_package_filename(
            package_id, created_at, platform, computer_name, login_name);
    const fs::path output_dir = request.output_dir.empty()
        ? path_from_utf8(default_output_dir())
        : request.output_dir;

    fs::create_directories(output_dir, ec);
    if (ec) {
        result.error = "failed to create feedback directory: " + ec.message();
        return result;
    }

    const fs::path package_path = output_dir / path_from_utf8(package_filename);
    fs::remove(package_path, ec);

    std::vector<FeedbackLogInclusion> log_results;
    std::vector<std::pair<std::string, std::string>> log_payloads;
    std::vector<std::string> used_entry_names;
    bool log_included = false;
    std::size_t log_tail_bytes = 0;
    for (const auto& source : request.logs) {
        if (source.path.empty()) continue;
        const std::size_t cap =
            source.max_bytes != 0 ? source.max_bytes : request.max_log_bytes;
        std::string tail;
        std::size_t tail_bytes = 0;
        const bool ok = read_tail(source.path, cap, &tail, &tail_bytes);

        FeedbackLogInclusion inclusion;
        inclusion.source_path = path_to_utf8(source.path);
        inclusion.included = ok;
        inclusion.entry_name = source.entry_name.empty()
            ? default_log_entry_name(source.path)
            : source.entry_name;
        if (ok) {
            inclusion.entry_name = unique_entry_name(inclusion.entry_name, used_entry_names);
            inclusion.tail_bytes = tail_bytes;
            log_included = true;
            log_tail_bytes += tail_bytes;
            log_payloads.emplace_back(inclusion.entry_name, std::move(tail));
        }
        log_results.push_back(std::move(inclusion));
    }

    // 合并包:每个成员各读一段尾巴(单文件不超过上限),按调用方给的顺序拼接,再对
    // 拼接结果整体取尾巴。顺序是从旧到新,所以超限时丢的总是最老的记录;裁掉的
    // 字节按顺序摊回各成员,metadata 里每个文件的 tail_bytes 才是真正进包的数。
    for (const auto& bundle : request.log_bundles) {
        const std::size_t cap =
            bundle.max_bytes != 0 ? bundle.max_bytes : request.max_log_bytes;
        struct Piece {
            std::string source_path;
            bool ok = false;
            std::string tail;
        };
        std::vector<Piece> pieces;
        std::string merged;
        for (const auto& path : bundle.paths) {
            if (path.empty()) continue;
            Piece piece;
            piece.source_path = path_to_utf8(path);
            piece.ok = read_tail(path, cap, &piece.tail, nullptr);
            if (piece.ok) merged += piece.tail;
            pieces.push_back(std::move(piece));
        }
        if (pieces.empty()) continue;

        const bool any_readable = std::any_of(
            pieces.begin(), pieces.end(), [](const Piece& piece) { return piece.ok; });
        std::string entry_name = bundle.entry_name.empty()
            ? default_log_entry_name(path_from_utf8(pieces.front().source_path))
            : bundle.entry_name;
        if (any_readable) entry_name = unique_entry_name(entry_name, used_entry_names);

        std::size_t cut = merged.size() > cap ? merged.size() - cap : 0;
        if (cut > 0) merged.erase(0, cut);
        for (auto& piece : pieces) {
            FeedbackLogInclusion inclusion;
            inclusion.source_path = std::move(piece.source_path);
            inclusion.included = piece.ok;
            inclusion.entry_name = entry_name;
            if (piece.ok) {
                // 显式模板实参:这个 TU 里 windows.h 的 min 宏会吃掉裸 std::min(。
                const std::size_t dropped = std::min<std::size_t>(cut, piece.tail.size());
                cut -= dropped;
                inclusion.tail_bytes = piece.tail.size() - dropped;
            }
            log_results.push_back(std::move(inclusion));
        }
        if (any_readable) {
            log_included = true;
            log_tail_bytes += merged.size();
            log_payloads.emplace_back(entry_name, std::move(merged));
        }
    }

    // 会话请求原文(trajectory.jsonl):每次 model_request 的完整消息与工具清单、
    // model_response 的正文 / 工具调用 / 用量。会话 JSONL 看不到发给模型的系统
    // 提示词和工具定义,跟同一时段别的客户端比对请求时只能靠它。只随会话附带,
    // 文件不存在不算失败。超限保留尾部(最近的请求),并丢掉被截断的半行,让每一行
    // 仍是完整 JSON;但如果截完一个换行都没有(单条记录就超限),保留这段残行,
    // 好过什么都不给。
    //
    // 文件里的 model_request 是增量形式(与上一次请求相同的内容不重复落盘),直接
    // 截文件尾部拿不到完整请求,所以这里取的是还原后的尾部。只有还没被压缩的
    // 超大旧文件(每行自带全量)才直接截尾,免得为一次反馈解析几个 GB。
    std::optional<FeedbackTrajectoryInclusion> trajectory;
    std::string trajectory_payload;
    if (has_session && !request.session_trajectory_path.empty()) {
        FeedbackTrajectoryInclusion inclusion;
        inclusion.entry_name = "session/" +
            sanitize_feedback_filename_component(request.session_id) +
            ".trajectory.jsonl";
        inclusion.source_path = path_to_utf8(request.session_trajectory_path);
        std::error_code size_ec;
        const auto size = fs::file_size(request.session_trajectory_path, size_ec);
        std::size_t tail_bytes = 0;
        if (!size_ec && size <= kSessionTrajectoryMaxScanBytes) {
            auto hydrated = load_hydrated_trajectory_tail(
                inclusion.source_path, request.max_trajectory_bytes);
            if (hydrated.available) {
                trajectory_payload = std::move(hydrated.text);
                inclusion.included = true;
                inclusion.size_bytes = size;
                inclusion.truncated = hydrated.truncated;
                inclusion.tail_bytes = trajectory_payload.size();
            }
        } else if (!size_ec && read_tail(request.session_trajectory_path,
                                         request.max_trajectory_bytes,
                                         &trajectory_payload, &tail_bytes)) {
            inclusion.included = true;
            inclusion.size_bytes = size;
            if (tail_bytes < size) {
                inclusion.truncated = true;
                const auto newline = trajectory_payload.find('\n');
                if (newline != std::string::npos &&
                    newline + 1 < trajectory_payload.size()) {
                    trajectory_payload.erase(0, newline + 1);
                }
            }
            inclusion.tail_bytes = trajectory_payload.size();
        }
        trajectory = std::move(inclusion);
    }

    std::vector<std::string> included_files;
    std::string session_entry;
    if (has_session) {
        session_entry =
            "session/" + sanitize_feedback_filename_component(request.session_id) + ".jsonl";
        included_files.push_back(session_entry);
    }
    if (trajectory && trajectory->included) included_files.push_back(trajectory->entry_name);
    for (const auto& [entry_name, _] : log_payloads) included_files.push_back(entry_name);
    included_files.push_back("feedback.json");

    nlohmann::json logs_metadata = nlohmann::json::array();
    for (const auto& inclusion : log_results) {
        logs_metadata.push_back({
            {"entry_name", inclusion.entry_name},
            {"path", inclusion.source_path},
            {"available", inclusion.included},
            {"tail_bytes", static_cast<std::uint64_t>(inclusion.tail_bytes)},
        });
    }

    nlohmann::json metadata = {
        {"source", request.source.empty() ? "tui" : request.source},
        {"feedback_text", request.feedback_text},
        {"session_id", has_session ? nlohmann::json(request.session_id) : nlohmann::json(nullptr)},
        {"selected_session_id", has_session ? nlohmann::json(request.session_id) : nlohmann::json(nullptr)},
        {"workspace_hash", request.workspace_hash},
        {"created_at", created_at},
        {"acecode_version", request.acecode_version},
        {"platform", platform},
        {"computer_name", computer_name},
        {"login_name", login_name},
        {"log_available", log_included},
        {"log_tail_bytes", static_cast<std::uint64_t>(log_tail_bytes)},
        {"logs", logs_metadata},
        {"included_files", included_files},
    };
    if (!log_results.empty()) {
        metadata["log_path"] = log_results.front().source_path;
    }
    if (trajectory) {
        metadata["trajectory"] = {
            {"entry_name", trajectory->entry_name},
            {"path", trajectory->source_path},
            {"available", trajectory->included},
            {"size_bytes", static_cast<std::uint64_t>(trajectory->size_bytes)},
            {"tail_bytes", static_cast<std::uint64_t>(trajectory->tail_bytes)},
            {"truncated", trajectory->truncated},
        };
    }

    const std::string metadata_text = metadata.dump(2);

    int zip_error = 0;
    zip_t* archive = zip_open(path_to_utf8(package_path).c_str(),
                              ZIP_CREATE | ZIP_TRUNCATE, &zip_error);
    if (!archive) {
        result.error = "failed to create feedback zip: " + zip_error_from_code(zip_error);
        return result;
    }

    std::string entry_error;
    bool ok = true;
    if (has_session) {
        ok = add_file_entry(archive, session_entry, request.session_jsonl_path, &entry_error);
    }
    if (ok && trajectory && trajectory->included) {
        ok = add_buffer_entry(archive, trajectory->entry_name, trajectory_payload, &entry_error);
    }
    for (const auto& [entry_name, content] : log_payloads) {
        if (!ok) break;
        ok = add_buffer_entry(archive, entry_name, content, &entry_error);
    }
    if (ok) {
        ok = add_buffer_entry(archive, "feedback.json", metadata_text, &entry_error);
    }

    if (!ok) {
        zip_discard(archive);
        fs::remove(package_path, ec);
        result.error = entry_error;
        return result;
    }

    if (zip_close(archive) != 0) {
        result.error = "failed to finish feedback zip";
        fs::remove(package_path, ec);
        return result;
    }

    result.ok = true;
    result.package_path = package_path;
    result.package_filename = package_filename;
    result.log_included = log_included;
    result.log_tail_bytes = log_tail_bytes;
    result.logs = std::move(log_results);
    result.trajectory = std::move(trajectory);
    result.included_files = std::move(included_files);
    return result;
}

bool validate_feedback_upload_url(const std::string& url,
                                  bool require_https,
                                  std::string* error) {
    if (!is_valid_upgrade_base_url(url)) {
        if (error) *error = "upgrade.base_url must be a non-empty http or https URL";
        return false;
    }
    if (require_https && normalize_upgrade_base_url(url).rfind("https://", 0) != 0) {
        if (error) {
            *error = "Microsoft Store installations require an HTTPS feedback service. "
                     "No feedback was uploaded. Configure an HTTPS service before retrying.";
        }
        return false;
    }
    return true;
}

FeedbackUploadResult upload_feedback_package(const FeedbackUploadRequest& request) {
    FeedbackUploadResult result;
    if (!validate_feedback_upload_url(request.upload_url,
                                     has_windows_package_identity(), &result.error)) {
        return result;
    }
    std::error_code ec;
    if (!fs::is_regular_file(request.package_path, ec)) {
        result.error = "feedback package not found: " + path_to_utf8(request.package_path);
        return result;
    }

    const std::string url = normalize_upgrade_base_url(request.upload_url);
    const std::string filename = request.package_filename.empty()
        ? request.package_path.filename().string()
        : request.package_filename;
    auto proxy_opts = network::proxy_options_for(url);
    cpr::Response response = cpr::Post(
        cpr::Url{url},
        cpr::Header{{"Accept", "application/json, text/plain, */*"},
                    {"User-Agent", "acecode-feedback"}},
        network::build_ssl_options(proxy_opts),
        proxy_opts.proxies,
        proxy_opts.auth,
        cpr::Timeout{request.timeout_ms},
        cpr::Multipart{
            {"file",
             cpr::Files{cpr::File{path_to_utf8(request.package_path), filename}},
             "application/zip"},
            {"filename", filename},
        });

    result.status_code = response.status_code;
    result.response_body = std::move(response.text);
    if (response.error.code != cpr::ErrorCode::OK) {
        result.error = response.error.message;
        return result;
    }
    if (response.status_code < 200 || response.status_code >= 300) {
        result.error = "HTTP " + std::to_string(response.status_code);
        return result;
    }
    try {
        if (!result.response_body.empty()) {
            auto body = nlohmann::json::parse(result.response_body);
            if (body.contains("success")) {
                if (!body["success"].is_boolean() || !body["success"].get<bool>()) {
                    result.error = "server returned success:false";
                    if (body.contains("error") && body["error"].is_string()) {
                        result.error += ": " + body["error"].get<std::string>();
                    }
                    return result;
                }
            }
        }
    } catch (...) {
        // Non-JSON 2xx responses are accepted for compatibility with simple file servers.
    }
    result.ok = true;
    return result;
}

} // namespace acecode::feedback
