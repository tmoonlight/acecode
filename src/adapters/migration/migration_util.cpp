#include "migration_util.hpp"

#include "utils/encoding.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;

namespace acecode::migration {

namespace {

// 去掉 // 与 /* */ 注释(字符串里的不动)以及 } / ] 前的结尾逗号。
std::string strip_jsonc(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char c = input[i];
        if (in_string) {
            out.push_back(c);
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') {
            in_string = true;
            out.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '/') {
            while (i < input.size() && input[i] != '\n') ++i;
            if (i < input.size()) out.push_back('\n');
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '*') {
            i += 2;
            while (i + 1 < input.size() && !(input[i] == '*' && input[i + 1] == '/')) ++i;
            ++i;
            continue;
        }
        if (c == ',') {
            std::size_t k = i + 1;
            while (k < input.size() && std::isspace(static_cast<unsigned char>(input[k]))) ++k;
            if (k < input.size() && (input[k] == '}' || input[k] == ']')) continue;
        }
        out.push_back(c);
    }
    return out;
}

} // namespace

std::optional<std::string> read_text_file(const fs::path& path, std::size_t max_bytes) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) return std::nullopt;
    const auto size = fs::file_size(path, ec);
    if (ec || size > max_bytes) return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return std::nullopt;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string text = buffer.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return text;
}

std::optional<nlohmann::json> read_json_file(const fs::path& path) {
    auto text = read_text_file(path);
    if (!text) return std::nullopt;
    try {
        return nlohmann::json::parse(*text);
    } catch (const std::exception&) {
    }
    try {
        return nlohmann::json::parse(strip_jsonc(*text));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::string strip_extended_prefix(std::string path) {
    if (path.rfind("\\\\?\\UNC\\", 0) == 0) return "\\\\" + path.substr(8);
    if (path.rfind("\\\\?\\", 0) == 0) return path.substr(4);
    if (path.rfind("//?/", 0) == 0) return path.substr(4);
    return path;
}

std::string path_compare_key(const std::string& raw) {
    const std::string stripped = strip_extended_prefix(raw);
    if (stripped.empty()) return {};
    std::error_code ec;
    fs::path p = path_from_utf8(stripped);
    fs::path normalized = fs::weakly_canonical(p, ec);
    if (ec || normalized.empty()) {
        ec.clear();
        normalized = fs::absolute(p, ec);
        if (ec || normalized.empty()) normalized = p;
    }
    std::string text = path_to_utf8_generic(normalized.lexically_normal());
    std::replace(text.begin(), text.end(), '\\', '/');
    while (text.size() > 1 && text.back() == '/') text.pop_back();
#ifdef _WIN32
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
#endif
    return text;
}

bool directory_exists(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    return fs::is_directory(path_from_utf8(strip_extended_prefix(path)), ec) && !ec;
}

bool file_exists(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec) && !ec;
}

std::string iso8601_from_ms(std::int64_t ms) {
    if (ms <= 0) return {};
    const auto tp = std::chrono::system_clock::time_point(std::chrono::milliseconds(ms));
    const std::time_t t = std::chrono::system_clock::to_time_t(tp);
    std::tm tm_buf{};
#ifdef _WIN32
    gmtime_s(&tm_buf, &t);
#else
    gmtime_r(&t, &tm_buf);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%Y-%m-%dT%H:%M:%S") << '.'
        << std::setw(3) << std::setfill('0') << (ms % 1000) << 'Z';
    return oss.str();
}

std::int64_t ms_from_iso8601(const std::string& text) {
    // 只认 UTC 写法 YYYY-MM-DDTHH:MM:SS(.fff)Z,两家工具都这么记。
    if (text.size() < 19) return 0;
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &s) != 6) {
        return 0;
    }
    int millis = 0;
    if (text.size() > 20 && text[19] == '.') {
        int digits = 0;
        for (std::size_t i = 20; i < text.size() && digits < 3 &&
                                std::isdigit(static_cast<unsigned char>(text[i])); ++i, ++digits) {
            millis = millis * 10 + (text[i] - '0');
        }
        while (digits++ < 3) millis *= 10;
    }
    // days_from_civil(Howard Hinnant)
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = static_cast<unsigned>((153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
    return ((days * 24 + h) * 60 + mi) * 60000LL + s * 1000LL + millis;
}

std::int64_t file_mtime_ms(const fs::path& path) {
    std::error_code ec;
    const auto ft = fs::last_write_time(path, ec);
    if (ec) return 0;
    const auto sys = std::chrono::time_point_cast<std::chrono::milliseconds>(
        ft - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    return sys.time_since_epoch().count();
}

std::string display_path(const std::string& path, const std::string& home) {
    const std::string clean = strip_extended_prefix(path);
    if (home.empty()) return clean;
    const std::string key = path_compare_key(clean);
    const std::string home_key = path_compare_key(home);
    if (!home_key.empty() && key.size() >= home_key.size() &&
        key.compare(0, home_key.size(), home_key) == 0 &&
        (key.size() == home_key.size() || key[home_key.size()] == '/')) {
        std::string rest = clean.size() > home.size() ? clean.substr(home.size()) : std::string{};
        std::replace(rest.begin(), rest.end(), '\\', '/');
        return "~" + rest;
    }
    return clean;
}

std::string truncate_title(const std::string& text, std::size_t max_bytes) {
    std::string single;
    single.reserve(text.size());
    bool space = false;
    for (char c : text) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            space = !single.empty();
            continue;
        }
        if (space) single.push_back(' ');
        space = false;
        single.push_back(c);
    }
    return truncate_utf8_prefix(single, max_bytes);
}

std::string sha256_of_text(const std::string& text) {
    return sha256_hex(text);
}

} // namespace acecode::migration
