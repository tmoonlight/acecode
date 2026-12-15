#include "plugin_install/official_plugin_news.hpp"

#include "plugins/plugin_manifest.hpp"
#include "plugins/plugin_store.hpp"
#include "utils/logger.hpp"
#include "utils/state_file.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <mutex>
#include <random>
#include <set>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// known 只增不删;工坊异常时每次上架一批新名字也不至于让文件无限长。
constexpr std::size_t kMaxKnownNames = 5000;

std::vector<std::string> name_list(const json& state, const char* key) {
    std::vector<std::string> names;
    if (!state.is_object() || !state.contains(key) || !state[key].is_array()) return names;
    for (const auto& item : state[key]) {
        if (!item.is_string()) continue;
        const std::string name = item.get<std::string>();
        if (!is_valid_plugin_name(name)) continue;
        if (std::find(names.begin(), names.end(), name) != names.end()) continue;
        names.push_back(name);
    }
    return names;
}

std::string string_field(const json& state, const char* key) {
    if (!state.is_object() || !state.contains(key) || !state[key].is_string()) return {};
    return state[key].get<std::string>();
}

bool contains(const std::vector<std::string>& names, const std::string& name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

// 只在内容真的变了时写回,返回是否写了。
bool assign_names(json& state, const char* key, const std::vector<std::string>& names) {
    if (state.contains(key) && state[key].is_array() && name_list(state, key) == names &&
        state[key].size() == names.size()) {
        return false;
    }
    state[key] = names;
    return true;
}

long long system_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

std::string catalog_news_path(const std::string& data_dir) {
    return path_to_utf8(path_from_utf8(plugins_home_dir(data_dir)) / "catalog-news.json");
}

std::chrono::milliseconds catalog_news_interval(std::uint64_t random_value) {
    const auto span = static_cast<std::uint64_t>((kCatalogNewsMaxInterval - kCatalogNewsMinInterval).count());
    return kCatalogNewsMinInterval + std::chrono::milliseconds(random_value % (span + 1));
}

bool merge_catalog_news(json& state, const OfficialCatalog& catalog, std::optional<long long> checked_at_ms) {
    if (!catalog.ok) return false;
    if (!state.is_object()) state = json::object();
    bool changed = false;
    if (checked_at_ms) {
        state["checked_at_ms"] = *checked_at_ms;
        changed = true;
    }

    std::vector<std::string> listed;
    std::set<std::string> installed;
    for (const auto& entry : catalog.plugins) {
        if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) continue;
        const std::string name = entry["name"].get<std::string>();
        if (!is_valid_plugin_name(name) || contains(listed, name)) continue;
        listed.push_back(name);
        if (entry.contains("installed") && entry["installed"].is_boolean() && entry["installed"].get<bool>()) {
            installed.insert(name);
        }
    }
    // 目录暂时是空的:不建基线、不动 known / unseen。
    if (listed.empty()) return changed;

    const bool baseline = !state.contains("known") || !state["known"].is_array() ||
                          string_field(state, "workshop") != catalog.workshop;
    std::vector<std::string> known = baseline ? listed : name_list(state, "known");
    std::vector<std::string> unseen = baseline ? std::vector<std::string>{} : name_list(state, "unseen");
    if (baseline) {
        state["workshop"] = catalog.workshop;
        changed = true;
    } else {
        for (const auto& name : listed) {
            if (contains(known, name)) continue;
            known.push_back(name);
            if (!installed.count(name)) unseen.push_back(name);
        }
    }
    // 下架了的、已经装上的,不再算新插件。
    unseen.erase(std::remove_if(unseen.begin(), unseen.end(), [&listed, &installed](const std::string& name) {
                     return !contains(listed, name) || installed.count(name) > 0;
                 }),
                 unseen.end());
    if (known.size() > kMaxKnownNames) known.erase(known.begin(), known.end() - kMaxKnownNames);
    changed = assign_names(state, "known", known) || changed;
    changed = assign_names(state, "unseen", unseen) || changed;
    return changed;
}

bool acknowledge_catalog_news(json& state, const std::vector<std::string>& names) {
    if (!state.is_object()) return false;
    auto unseen = name_list(state, "unseen");
    const auto before = unseen.size();
    unseen.erase(std::remove_if(unseen.begin(), unseen.end(),
                                [&names](const std::string& name) { return contains(names, name); }),
                 unseen.end());
    if (unseen.size() == before) return false;
    state["unseen"] = unseen;
    return true;
}

std::vector<std::string> catalog_news_unseen(const json& state) {
    return name_list(state, "unseen");
}

long long catalog_news_checked_at(const json& state) {
    if (!state.is_object() || !state.contains("checked_at_ms") || !state["checked_at_ms"].is_number_integer()) {
        return 0;
    }
    return state["checked_at_ms"].get<long long>();
}

std::vector<std::string> read_catalog_news(const std::string& data_dir) {
    return catalog_news_unseen(read_state_json_at(catalog_news_path(data_dir)));
}

bool record_catalog_news(const std::string& data_dir, const OfficialCatalog& catalog,
                         std::optional<long long> checked_at_ms) {
    if (!catalog.ok) return false;
    std::error_code ec;
    fs::create_directories(path_from_utf8(plugins_home_dir(data_dir)), ec);
    const auto result = update_state_json_at(catalog_news_path(data_dir), [&catalog, checked_at_ms](json& state) {
        return merge_catalog_news(state, catalog, checked_at_ms);
    });
    return result.persisted;
}

std::optional<std::vector<std::string>> acknowledge_catalog_news_file(const std::string& data_dir,
                                                                      const std::vector<std::string>& names) {
    const auto result = update_state_json_at(catalog_news_path(data_dir), [&names](json& state) {
        return acknowledge_catalog_news(state, names);
    });
    if (!result.persisted) return std::nullopt;
    return catalog_news_unseen(result.state);
}

struct CatalogNewsWatcher::Shared {
    std::string data_dir;
    std::shared_ptr<OfficialPluginCatalog> catalog;
    CatalogNewsWatchHooks hooks;
    std::atomic<bool> stopped{false};

    // 检测这一轮的状态,只在 tick 里用。
    std::mutex tick_mu;
    bool startup_pending = true;
    long long due_ms = 0;
    std::mt19937_64 rng{std::random_device{}()};

    std::mutex publish_mu;
    std::optional<std::vector<std::string>> published;

    long long now() const { return hooks.now_ms ? hooks.now_ms() : system_now_ms(); }
    std::chrono::milliseconds next_interval() { return catalog_news_interval(hooks.random ? hooks.random() : rng()); }
};

namespace {

void run_tick(CatalogNewsWatcher::Shared& s) {
    std::lock_guard<std::mutex> lock(s.tick_mu);
    if (s.stopped.load()) return;
    const long long now = s.now();
    if (!s.startup_pending && now < s.due_ms) return;
    const long long last = catalog_news_checked_at(read_state_json_at(catalog_news_path(s.data_dir)));
    const long long window = (s.startup_pending ? kCatalogNewsStartupDedupe : kCatalogNewsMinInterval).count();
    if (last > 0 && now >= last && now - last < window) {
        // 别的 daemon 刚查过:跟着它的时间排下一次,不重复联网。
        s.due_ms = (s.startup_pending ? now : last) + s.next_interval().count();
    } else {
        const std::string base = s.hooks.update_base ? s.hooks.update_base() : std::string{};
        const auto catalog = s.catalog->list(s.data_dir, base, true);
        if (s.stopped.load()) return;
        if (catalog.ok) {
            if (!record_catalog_news(s.data_dir, catalog, now)) LOG_WARN("[plugins] cannot save catalog news");
            s.due_ms = now + s.next_interval().count();
        } else {
            LOG_WARN("[plugins] catalog news check failed: " + catalog.error);
            s.due_ms = now + kCatalogNewsRetryAfterFailure.count();
        }
    }
    s.startup_pending = false;
}

void run_publish(CatalogNewsWatcher::Shared& s) {
    std::lock_guard<std::mutex> lock(s.publish_mu);
    if (s.stopped.load()) return;
    auto unseen = read_catalog_news(s.data_dir);
    if (s.published && *s.published == unseen) return;
    const bool first = !s.published;
    s.published = unseen;
    if (first && unseen.empty()) return;
    std::string names;
    for (const auto& name : unseen) names += (names.empty() ? "" : ", ") + name;
    LOG_INFO("[plugins] new official plugins: " + (names.empty() ? std::string("none") : names));
    if (s.hooks.publish) s.hooks.publish(unseen);
}

} // namespace

CatalogNewsWatcher::CatalogNewsWatcher(std::string data_dir,
                                       std::shared_ptr<OfficialPluginCatalog> catalog,
                                       CatalogNewsWatchHooks hooks)
    : shared_(std::make_shared<Shared>()) {
    shared_->data_dir = std::move(data_dir);
    shared_->catalog = catalog ? std::move(catalog) : std::make_shared<OfficialPluginCatalog>();
    shared_->hooks = std::move(hooks);
}

CatalogNewsWatcher::~CatalogNewsWatcher() {
    stop();
}

void CatalogNewsWatcher::start() {
    if (thread_.joinable() || shared_->stopped.load()) return;
    thread_ = JoiningThread([shared = shared_](StopToken token) {
        while (!token.stop_requested()) {
            try {
                run_tick(*shared);
                run_publish(*shared);
            } catch (const std::exception& e) {
                LOG_WARN(std::string("[plugins] catalog news watcher: ") + e.what());
            } catch (...) {
                LOG_WARN("[plugins] catalog news watcher: unknown error");
            }
            if (token.wait_for(shared->hooks.tick)) break;
        }
    });
}

void CatalogNewsWatcher::stop() {
    shared_->stopped.store(true);
    thread_.request_stop();
    thread_.join();
}

void CatalogNewsWatcher::tick() {
    run_tick(*shared_);
}

void CatalogNewsWatcher::publish_if_changed() {
    run_publish(*shared_);
}

} // namespace acecode::plugins
