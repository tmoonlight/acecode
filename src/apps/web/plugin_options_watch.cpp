#include "web/plugin_options_watch.hpp"

#include "plugin_install/plugin_install.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>
#include <system_error>

namespace acecode::web {

using nlohmann::json;
namespace fs = std::filesystem;

struct PluginOptionsWatch::Shared {
    std::string data_dir;
    Publish publish;
    std::function<void()> refresh;
    std::mutex mu;  // 串行化后台线程与 check_now
    bool has_baseline = false;
    fs::file_time_type mtime{};
    std::uintmax_t size = 0;
    bool present = false;
    std::map<std::string, PluginOptionState> states;
    std::atomic<bool> stopped{false};
};

std::map<std::string, PluginOptionState> plugin_option_states(const plugins::PluginStoreState& store) {
    std::map<std::string, PluginOptionState> out;
    for (const auto& plugin : store.plugins) {
        PluginOptionState state;
        state.revision = plugin.options_revision;
        state.options = plugin.options.is_object() ? plugin.options : json::object();
        state.secret_keys = plugin.secret_keys;
        std::sort(state.secret_keys.begin(), state.secret_keys.end());
        state.last_changed = plugin.options_changed;
        out[plugin.name] = std::move(state);
    }
    return out;
}

std::map<std::string, std::vector<std::string>> changed_plugin_options(
    const std::map<std::string, PluginOptionState>& before,
    const std::map<std::string, PluginOptionState>& after) {
    std::map<std::string, std::vector<std::string>> out;
    for (const auto& [name, next] : after) {
        const auto found = before.find(name);
        if (found == before.end()) continue;
        const auto& prev = found->second;
        std::set<std::string> keys;
        if (next.revision != prev.revision) keys.insert(next.last_changed.begin(), next.last_changed.end());
        if (next.revision != prev.revision + 1 || keys.empty()) {
            for (auto it = next.options.begin(); it != next.options.end(); ++it) {
                if (!prev.options.contains(it.key()) || prev.options[it.key()] != it.value()) keys.insert(it.key());
            }
            for (auto it = prev.options.begin(); it != prev.options.end(); ++it) {
                if (!next.options.contains(it.key())) keys.insert(it.key());
            }
            std::vector<std::string> flipped;
            std::set_symmetric_difference(prev.secret_keys.begin(), prev.secret_keys.end(),
                                          next.secret_keys.begin(), next.secret_keys.end(),
                                          std::back_inserter(flipped));
            keys.insert(flipped.begin(), flipped.end());
        }
        if (keys.empty() && next.revision == prev.revision) continue;
        out[name] = std::vector<std::string>(keys.begin(), keys.end());
    }
    return out;
}

namespace {

void check(PluginOptionsWatch::Shared& shared) {
    std::lock_guard<std::mutex> lock(shared.mu);
    if (shared.stopped.load()) return;
    const fs::path path = path_from_utf8(plugins::plugin_registry_path(shared.data_dir));
    std::error_code ec;
    const bool present = fs::is_regular_file(path, ec);
    fs::file_time_type mtime{};
    std::uintmax_t size = 0;
    if (present) {
        mtime = fs::last_write_time(path, ec);
        size = fs::file_size(path, ec);
    }
    if (shared.has_baseline && present == shared.present && mtime == shared.mtime && size == shared.size) return;
    shared.present = present;
    shared.mtime = mtime;
    shared.size = size;
    auto states = plugin_option_states(plugins::read_plugin_store(shared.data_dir));
    if (!shared.has_baseline) {
        shared.has_baseline = true;
        shared.states = std::move(states);
        return;
    }
    const auto changes = changed_plugin_options(shared.states, states);
    shared.states = std::move(states);
    if (!changes.empty() && shared.refresh) {
        try {
            shared.refresh();
        } catch (const std::exception& e) {
            LOG_WARN(std::string("[plugins] runtime refresh after option change failed: ") + e.what());
        }
    }
    if (!shared.publish) return;
    for (const auto& [name, keys] : changes) {
        const auto report = plugins::installed_plugin_report(shared.data_dir, name);
        if (!report) continue;
        json payload = {
            {"plugin", name},
            {"revision", report->value("optionsRevision", static_cast<std::int64_t>(0))},
            {"changed", keys},
            {"options", report->value("options", json::array())},
        };
        try {
            shared.publish(payload);
        } catch (...) {
        }
    }
}

} // namespace

PluginOptionsWatch::PluginOptionsWatch(std::string data_dir, Publish publish, std::function<void()> refresh)
    : shared_(std::make_shared<Shared>()) {
    shared_->data_dir = std::move(data_dir);
    shared_->publish = std::move(publish);
    shared_->refresh = std::move(refresh);
}

PluginOptionsWatch::~PluginOptionsWatch() {
    stop();
}

void PluginOptionsWatch::start() {
    if (thread_.joinable() || shared_->stopped.load()) return;
    thread_ = JoiningThread([shared = shared_](StopToken token) {
        while (!token.stop_requested()) {
            try {
                check(*shared);
            } catch (const std::exception& e) {
                LOG_WARN(std::string("[plugins] options watch: ") + e.what());
            } catch (...) {
                LOG_WARN("[plugins] options watch: unknown error");
            }
            if (token.wait_for(std::chrono::seconds(1))) break;
        }
    });
}

void PluginOptionsWatch::stop() {
    shared_->stopped.store(true);
    thread_.request_stop();
    thread_.join();
}

void PluginOptionsWatch::check_now() {
    try {
        check(*shared_);
    } catch (const std::exception& e) {
        LOG_WARN(std::string("[plugins] options watch: ") + e.what());
    }
}

} // namespace acecode::web
