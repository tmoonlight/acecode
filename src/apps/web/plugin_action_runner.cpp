#include "web/plugin_action_runner.hpp"

#include "platform/process/piped_process.hpp"
#include "plugins/plugin_options.hpp"
#include "utils/joining_thread.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <system_error>

namespace acecode::web {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxLineBytes = 1024 * 1024;
constexpr std::size_t kMaxNotifyBytes = 500;
constexpr std::size_t kMaxUrlBytes = 2048;
constexpr std::size_t kMaxResultBytes = 64 * 1024;
// 子进程退出后,它拉起的常驻孙进程可能还握着标准输出:再读这么久就收尾。
constexpr auto kDrainAfterExit = std::chrono::milliseconds(500);

std::string run_key(const std::string& plugin, const std::string& action) {
    return plugin + '\n' + action;
}

// 截到不超过 limit 字节,不切断 UTF-8 字符。
std::string clip_utf8(std::string text, std::size_t limit) {
    if (text.size() <= limit) return text;
    std::size_t cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    text.resize(cut);
    return text;
}

bool http_url(const std::string& url) {
    return url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0;
}

struct RunSpec {
    std::string plugin;
    std::string action;
    std::string run_id;
    std::vector<std::string> argv;
    std::string cwd;
    std::vector<std::pair<std::string, std::string>> env;
    std::string stdin_line;
    int timeout_ms = 60000;
    bool resident = false;
};

} // namespace

struct PluginActionRunner::Shared {
    std::string data_dir;
    PluginActionHooks hooks;
    mutable std::mutex mu;
    struct Run {
        std::string run_id;
        std::shared_ptr<std::atomic<bool>> finished = std::make_shared<std::atomic<bool>>(false);
        JoiningThread thread;
    };
    std::map<std::string, std::shared_ptr<Run>> runs;
    bool stopped = false;

    void publish(const RunSpec& spec, json payload) const {
        if (!hooks.publish) return;
        payload["plugin"] = spec.plugin;
        payload["action"] = spec.action;
        payload["runId"] = spec.run_id;
        try {
            hooks.publish(payload);
        } catch (...) {
        }
    }
};

std::optional<json> parse_plugin_action_event(const std::string& line) {
    if (line.empty() || line.size() > kMaxLineBytes) return std::nullopt;
    const json value = json::parse(line, nullptr, false);
    if (value.is_discarded() || !value.is_object()) return std::nullopt;
    const auto event = value.find("event");
    if (event == value.end() || !event->is_string()) return std::nullopt;
    const std::string name = event->get<std::string>();
    if (name == "set_options") {
        const auto options = value.find("options");
        if (options == value.end() || !options->is_object()) return std::nullopt;
        return json{{"event", name}, {"options", *options}};
    }
    if (name == "open_url") {
        const std::string url = value.value("url", std::string{});
        if (!http_url(url) || url.size() > kMaxUrlBytes) return std::nullopt;
        return json{{"event", name}, {"url", url}};
    }
    if (name == "notify") {
        const std::string text = clip_utf8(value.value("text", std::string{}), kMaxNotifyBytes);
        if (text.empty()) return std::nullopt;
        std::string level = value.value("level", std::string("info"));
        if (level != "ok" && level != "error") level = "info";
        return json{{"event", name}, {"text", text}, {"level", level}};
    }
    if (name == "result") {
        json out = {{"event", name}, {"ok", value.value("ok", true) == true}};
        out["message"] = clip_utf8(value.value("message", std::string{}), kMaxNotifyBytes);
        const auto data = value.find("data");
        if (data != value.end() && data->dump().size() <= kMaxResultBytes) out["data"] = *data;
        return out;
    }
    return std::nullopt;
}

std::vector<std::string> plugin_action_argv(const plugins::LoadedPlugin& plugin,
                                            const plugins::SettingsActionSpec& action,
                                            std::string* error) {
#ifdef _WIN32
    const std::string relative = action.command_windows.empty() ? action.command : action.command_windows;
#else
    const std::string relative = action.command;
#endif
    if (relative.empty()) {
        if (error) *error = "this action has no program for this system";
        return {};
    }
    const auto path = plugins::resolve_contained_path(plugin.root, relative);
    std::error_code ec;
    if (!path || !fs::is_regular_file(*path, ec)) {
        if (error) *error = "the action's program is missing: " + relative;
        return {};
    }
    std::vector<std::string> argv{path_to_utf8(*path)};
    for (const auto& arg : action.args) argv.push_back(plugins::substitute_plugin_variables(arg, plugin));
    return argv;
}

namespace {

void handle_event(const std::shared_ptr<PluginActionRunner::Shared>& shared,
                  const RunSpec& spec,
                  const json& event,
                  json& result) {
    const std::string name = event.value("event", std::string{});
    if (name == "set_options") {
        const auto written = plugins::write_plugin_options(shared->data_dir, spec.plugin, event["options"]);
        if (!written.ok) {
            shared->publish(spec, {{"type", "options_rejected"}, {"error", written.error}});
            return;
        }
        if (!written.changed.empty() && shared->hooks.options_written) shared->hooks.options_written(spec.plugin);
        return;
    }
    if (name == "open_url") {
        shared->publish(spec, {{"type", "open_url"}, {"url", event["url"]}});
        return;
    }
    if (name == "notify") {
        shared->publish(spec, {{"type", "notify"}, {"text", event["text"]}, {"level", event["level"]}});
        return;
    }
    if (name == "result") result = event;
}

void run_action(StopToken token,
                std::shared_ptr<PluginActionRunner::Shared> shared,
                RunSpec spec,
                std::shared_ptr<std::atomic<bool>> finished) {
    platform::PipedProcess process;
    platform::SpawnOptions spawn;
    spawn.argv = spec.argv;
    spawn.cwd = spec.cwd;
    spawn.extra_env = spec.env;
    spawn.kill_process_tree = true;  // .cmd 外壳与常驻服务拉起的子进程一起结束
    std::string error;
    if (!process.start(spawn, &error)) {
        LOG_WARN("[plugins] action " + spec.plugin + "/" + spec.action + " cannot start: " + error);
        shared->publish(spec, {{"type", "exit"}, {"ok", false}, {"reason", "start_failed"}, {"exitCode", -1}});
        finished->store(true);
        return;
    }
    process.write_stdin(spec.stdin_line.data(), spec.stdin_line.size(), &error);
    process.close_stdin();
    shared->publish(spec, {{"type", "started"}, {"resident", spec.resident}});

    const auto started = Clock::now();
    const auto deadline = started + std::chrono::milliseconds(spec.timeout_ms);
    std::string buffer;
    bool discarding = false;  // 当前这一行已超长,丢到下一个换行为止
    json result;
    bool stopped = false;
    bool timed_out = false;
    bool exited = false;
    Clock::time_point exited_at;
    std::vector<char> chunk(16 * 1024);
    for (;;) {
        if (token.stop_requested()) {
            stopped = true;
            process.kill_child();
            break;
        }
        if (!spec.resident && Clock::now() >= deadline) {
            timed_out = true;
            process.kill_child();
            break;
        }
        bool idle = false;
        const long read = process.read_stdout_for(chunk.data(), chunk.size(), 200, &idle);
        if (read > 0) {
            buffer.append(chunk.data(), static_cast<std::size_t>(read));
            std::size_t start = 0;
            for (std::size_t newline; (newline = buffer.find('\n', start)) != std::string::npos; start = newline + 1) {
                if (discarding) {
                    discarding = false;
                    continue;
                }
                std::string line = buffer.substr(start, newline - start);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (auto event = parse_plugin_action_event(line)) handle_event(shared, spec, *event, result);
            }
            buffer.erase(0, start);
            if (buffer.size() > kMaxLineBytes) {
                buffer.clear();
                discarding = true;
            }
        } else if (read < 0 || (read == 0 && !idle)) {
            break;  // 读错误或 EOF
        }
        if (!exited && process.wait_exit(0)) {
            exited = true;
            exited_at = Clock::now();
        }
        if (exited && Clock::now() - exited_at > kDrainAfterExit) break;
    }
    if (!discarding && !buffer.empty()) {
        if (auto event = parse_plugin_action_event(buffer)) handle_event(shared, spec, *event, result);
    }
    process.wait_exit(2000);
    const int exit_code = process.exit_code();
    // 程序自己结束的:它打开的浏览器等留着;停止 / 超时才连同子孙进程一起结束(上面已 kill_child)。
    if (!stopped && !timed_out) process.detach_process_tree();
    process.terminate();

    json payload = {{"type", "exit"}, {"exitCode", exit_code}};
    if (stopped) {
        payload["ok"] = false;
        payload["reason"] = "stopped";
    } else if (timed_out) {
        payload["ok"] = false;
        payload["reason"] = "timeout";
    } else if (result.is_object()) {
        payload["ok"] = result.value("ok", true);
        payload["reason"] = "result";
        payload["message"] = result.value("message", std::string{});
        if (result.contains("data")) payload["data"] = result["data"];
    } else {
        payload["ok"] = exit_code == 0;
        payload["reason"] = exit_code == 0 ? "exited" : "exit_code";
    }
    LOG_INFO("[plugins] action " + spec.plugin + "/" + spec.action + " finished: " +
             payload.value("reason", std::string{}) + " (exit " + std::to_string(exit_code) + ")");
    shared->publish(spec, std::move(payload));
    finished->store(true);
}

// 从表里取走(并等待)指定的运行;调用方不持有 shared->mu。
void join_runs(std::vector<std::shared_ptr<PluginActionRunner::Shared::Run>> runs) {
    for (auto& run : runs) {
        run->thread.request_stop();
        run->thread.join();
    }
}

} // namespace

PluginActionRunner::PluginActionRunner(std::string data_dir, PluginActionHooks hooks)
    : shared_(std::make_shared<Shared>()) {
    shared_->data_dir = std::move(data_dir);
    shared_->hooks = std::move(hooks);
}

PluginActionRunner::~PluginActionRunner() {
    stop_all();
}

bool PluginActionRunner::start(const plugins::LoadedPlugin& plugin,
                               const plugins::SettingsActionSpec& action,
                               const std::string& run_id,
                               const json& args,
                               std::string* error) {
    RunSpec spec;
    spec.argv = plugin_action_argv(plugin, action, error);
    if (spec.argv.empty()) return false;
    spec.plugin = plugin.name;
    spec.action = action.id;
    spec.run_id = run_id;
    spec.cwd = path_to_utf8(plugin.root);
    for (const auto& [key, value] : plugins::plugin_hook_environment(plugin)) spec.env.emplace_back(key, value);
    spec.env.emplace_back("ACECODE_PLUGIN_ACTION", action.id);
    spec.env.emplace_back("ACECODE_PLUGIN_ACTION_RUN_ID", run_id);
    spec.stdin_line = json{{"action", action.id}, {"args", args.is_object() ? args : json::object()},
                           {"run_id", run_id}}.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
    spec.timeout_ms = action.timeout_ms;
    spec.resident = action.resident;

    const std::string key = run_key(plugin.name, action.id);
    std::vector<std::shared_ptr<Shared::Run>> previous;
    {
        std::lock_guard<std::mutex> lock(shared_->mu);
        if (shared_->stopped) {
            if (error) *error = "ACECode is shutting down";
            return false;
        }
        const auto found = shared_->runs.find(key);
        if (found != shared_->runs.end()) {
            previous.push_back(found->second);
            shared_->runs.erase(found);
        }
    }
    join_runs(std::move(previous));  // 同一个动作只留一个实例:先结束旧的

    auto run = std::make_shared<Shared::Run>();
    run->run_id = run_id;
    run->thread = JoiningThread(run_action, shared_, std::move(spec), run->finished);
    std::vector<std::shared_ptr<Shared::Run>> finished;
    {
        std::lock_guard<std::mutex> lock(shared_->mu);
        if (!shared_->stopped) {
            for (auto it = shared_->runs.begin(); it != shared_->runs.end();) {
                if (it->second->finished->load()) {
                    finished.push_back(it->second);
                    it = shared_->runs.erase(it);
                } else {
                    ++it;
                }
            }
            shared_->runs[key] = run;
            run.reset();
        }
    }
    join_runs(std::move(finished));
    if (run) join_runs({run});  // 期间开始退出:不登记,直接结束
    return true;
}

bool PluginActionRunner::stop(const std::string& plugin, const std::string& action) {
    std::shared_ptr<Shared::Run> run;
    {
        std::lock_guard<std::mutex> lock(shared_->mu);
        const auto found = shared_->runs.find(run_key(plugin, action));
        if (found == shared_->runs.end()) return false;
        run = found->second;
        shared_->runs.erase(found);
    }
    const bool was_running = !run->finished->load();
    join_runs({run});
    return was_running;
}

void PluginActionRunner::stop_plugin(const std::string& plugin) {
    std::vector<std::shared_ptr<Shared::Run>> runs;
    {
        std::lock_guard<std::mutex> lock(shared_->mu);
        const std::string prefix = plugin + '\n';
        for (auto it = shared_->runs.begin(); it != shared_->runs.end();) {
            if (it->first.rfind(prefix, 0) == 0) {
                runs.push_back(it->second);
                it = shared_->runs.erase(it);
            } else {
                ++it;
            }
        }
    }
    join_runs(std::move(runs));
}

void PluginActionRunner::stop_all() {
    std::vector<std::shared_ptr<Shared::Run>> runs;
    {
        std::lock_guard<std::mutex> lock(shared_->mu);
        shared_->stopped = true;
        for (auto& [key, run] : shared_->runs) runs.push_back(run);
        shared_->runs.clear();
    }
    join_runs(std::move(runs));
}

std::vector<std::string> PluginActionRunner::running(const std::string& plugin) const {
    std::vector<std::string> out;
    std::lock_guard<std::mutex> lock(shared_->mu);
    const std::string prefix = plugin + '\n';
    for (const auto& [key, run] : shared_->runs) {
        if (key.rfind(prefix, 0) == 0 && !run->finished->load()) out.push_back(key.substr(prefix.size()));
    }
    return out;
}

} // namespace acecode::web
