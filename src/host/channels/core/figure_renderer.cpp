#include "figure_renderer.hpp"

#include "platform/crypto/secure_random.hpp"
#include "platform/process/process_runner.hpp"
#include "platform/process/which.hpp"
#include "utils/utf8_path.hpp"

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <cwchar>
#endif

namespace acecode::channels::core {
namespace fs = std::filesystem;
namespace {

constexpr auto kSourceLifetime = std::chrono::seconds(60);
constexpr auto kStaleWorkDir = std::chrono::minutes(10);

struct SourceEntry {
    std::string kind;
    std::string source;
    std::chrono::steady_clock::time_point expires;
    bool fetched = false;
};

std::mutex& sources_mu() {
    static std::mutex mu;
    return mu;
}

std::map<std::string, SourceEntry>& sources() {
    static std::map<std::string, SourceEntry> map;
    return map;
}

void purge_expired_locked() {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = sources().begin(); it != sources().end();)
        it = it->second.expires < now ? sources().erase(it) : std::next(it);
}

std::string random_name(std::size_t length) {
    auto token = platform::secure_random_token(length);
    if (!token.empty()) return token;
    static std::atomic<std::uint64_t> counter{0};
    return std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
           std::to_string(++counter);
}

bool is_file(const std::string& path) {
    std::error_code ec;
    return !path.empty() && fs::is_regular_file(path_from_utf8(path), ec);
}

#ifdef _WIN32
std::string env_utf8(const wchar_t* name) {
    const wchar_t* value = _wgetenv(name);
    return value ? path_to_utf8(fs::path(value)) : std::string{};
}
#endif

// 上次没删掉的临时目录(浏览器当时还占着文件)。
void sweep_stale(const fs::path& work_dir) {
    std::error_code ec;
    if (!fs::is_directory(work_dir, ec)) return;
    const auto now = fs::file_time_type::clock::now();
    for (const auto& entry : fs::directory_iterator(work_dir, ec)) {
        std::error_code item_ec;
        const auto written = entry.last_write_time(item_ec);
        if (!item_ec && now - written > kStaleWorkDir) fs::remove_all(entry.path(), item_ec);
    }
}

std::string read_all(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

std::string register_figure_source(const std::string& kind, const std::string& source) {
    std::lock_guard<std::mutex> lock(sources_mu());
    purge_expired_locked();
    const auto token = random_name(24);
    sources()[token] = {kind, source, std::chrono::steady_clock::now() + kSourceLifetime};
    return token;
}

std::optional<nlohmann::json> find_figure_source(const std::string& token) {
    std::lock_guard<std::mutex> lock(sources_mu());
    purge_expired_locked();
    const auto it = sources().find(token);
    if (it == sources().end()) return std::nullopt;
    it->second.fetched = true;
    return nlohmann::json{{"kind", it->second.kind}, {"source", it->second.source}};
}

bool figure_source_fetched(const std::string& token) {
    std::lock_guard<std::mutex> lock(sources_mu());
    const auto it = sources().find(token);
    return it != sources().end() && it->second.fetched;
}

void forget_figure_source(const std::string& token) {
    std::lock_guard<std::mutex> lock(sources_mu());
    sources().erase(token);
}

std::string find_render_browser(const std::string& override_path) {
    if (is_file(override_path)) return override_path;
    std::vector<std::string> candidates;
#ifdef _WIN32
    const auto x86 = env_utf8(L"ProgramFiles(x86)");
    const auto programs = env_utf8(L"ProgramFiles");
    const auto local = env_utf8(L"LOCALAPPDATA");
    for (const auto& base : {x86, programs, local}) {
        if (base.empty()) continue;
        candidates.push_back(base + "\\Microsoft\\Edge\\Application\\msedge.exe");
        candidates.push_back(base + "\\Google\\Chrome\\Application\\chrome.exe");
    }
#elif defined(__APPLE__)
    candidates = {"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
                  "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
                  "/Applications/Chromium.app/Contents/MacOS/Chromium"};
#else
    for (const char* name : {"google-chrome", "google-chrome-stable", "chromium", "chromium-browser",
                             "microsoft-edge", "microsoft-edge-stable"}) {
        if (const auto found = platform::which(name)) candidates.push_back(*found);
    }
#endif
    for (const auto& candidate : candidates)
        if (is_file(candidate)) return candidate;
    return {};
}

std::vector<std::string> render_browser_args(const std::string& url, const fs::path& profile, const fs::path& screenshot,
                                             int width_css, int height_css, double scale) {
    std::ostringstream scale_text;
    scale_text << scale;
    return {"--headless=new",
            "--disable-gpu",
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-extensions",
            "--disable-sync",
            "--hide-scrollbars",
            "--mute-audio",
            // 新版无头模式默认把沙箱 iframe 放进单独的进程,配合虚拟时间截图时那一块是空白
            // (Edge 实测);图都画在沙箱 iframe 里,所以放回同一进程。沙箱本身的限制不变。
            "--disable-features=IsolateSandboxedIframes",
            "--user-data-dir=" + path_to_utf8(profile),
            "--window-size=" + std::to_string(width_css) + "," + std::to_string(height_css),
            "--force-device-scale-factor=" + scale_text.str(),
            // 虚拟时间:页面空闲时快进,给取源码、加载画图代码与脚本执行留足时间又不真等。
            "--virtual-time-budget=8000",
            "--screenshot=" + path_to_utf8(screenshot),
            url};
}

FigureRenderer::FigureRenderer(FigureRendererOptions options) : options_(std::move(options)) {}

FigureRenderResult FigureRenderer::render(const std::string& kind, const std::string& source) {
    std::lock_guard<std::mutex> lock(mu_);
    FigureRenderResult result;
    const auto browser = find_render_browser(options_.browser_override ? options_.browser_override() : std::string{});
    if (browser.empty()) {
        result.error = "没有找到可用来渲染图的浏览器(Edge / Chrome / Chromium)";
        return result;
    }
    const auto base = options_.base_url ? options_.base_url() : std::string{};
    if (base.empty()) {
        result.error = "不知道 daemon 的本机地址";
        return result;
    }
    sweep_stale(options_.work_dir);
    const auto dir = options_.work_dir / ("r-" + random_name(12));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        result.error = "无法创建渲染目录:" + ec.message();
        return result;
    }
    const auto shot = dir / "figure.png";
    const auto token = register_figure_source(kind, source);
    const auto url = base + "/visual-render.html#token=" + token;
    const auto timeout_ms = static_cast<int>(options_.timeout.count());
    const auto deadline = std::chrono::steady_clock::now() + options_.timeout;
    platform::ProcessSpec spec{browser, render_browser_args(url, dir / "profile", shot, options_.width_css,
                                                            options_.height_css, options_.scale)};
    HookProcessOptions process_options;
    process_options.timeout_ms = timeout_ms;
    // Edge 的启动器几十毫秒就退出,真正截图的是它拉起的进程:启动器退出时不能就此结束整棵进程树
    // (那样永远写不出截图),而是等截图写好(大小 200 毫秒不变)或超时,再结束剩下的浏览器进程。
    // 图里的脚本死循环时浏览器永远不退出,超时后同样被结束,不会留下进程。
    process_options.terminate_process_tree = true;
    std::uintmax_t seen_size = 0;
    auto seen_at = std::chrono::steady_clock::now();
    process_options.tree_done = [&shot, &seen_size, &seen_at] {
        std::error_code size_ec;
        const auto size = fs::file_size(shot, size_ec);
        const auto now = std::chrono::steady_clock::now();
        if (size_ec || size == 0 || size != seen_size) {
            seen_size = size_ec ? 0 : size;
            seen_at = now;
            return false;
        }
        return now - seen_at >= std::chrono::milliseconds(200);
    };
    const auto run = run_hook_process(spec, {}, path_to_utf8(dir), process_options);
    if (!run.started) {
        result.error = "浏览器没能启动:" + run.error;
    } else {
        // 通常上面已经等到截图;建不了作业对象时启动器一退出就返回,在这里接着等文件写完。
        std::uintmax_t last = 0;
        while (std::chrono::steady_clock::now() < deadline) {
            std::error_code size_ec;
            const auto size = fs::file_size(shot, size_ec);
            if (!size_ec && size > 0 && size == last) {
                result.png = read_all(shot);
                break;
            }
            last = size_ec ? 0 : size;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        if (result.png.empty()) result.error = run.timed_out ? "浏览器渲染超时" : "浏览器没有写出截图";
    }
    if (!result.png.empty() && !figure_source_fetched(token)) {
        result.png.clear();
        result.error = "浏览器打开的不是渲染页(这个 ACECode 的网页里没有 visual-render.html)";
    }
    forget_figure_source(token);
    result.ok = !result.png.empty();
    result.scale = options_.scale;
    // 浏览器可能还占着用户目录里的文件:删不掉的留给下次清理。
    for (int attempt = 0; attempt < 5; ++attempt) {
        std::error_code remove_ec;
        fs::remove_all(dir, remove_ec);
        if (!remove_ec) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return result;
}

} // namespace acecode::channels::core
