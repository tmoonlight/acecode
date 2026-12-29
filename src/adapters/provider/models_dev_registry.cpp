#include "models_dev_registry.hpp"
#include "models_dev_archive.hpp"
#include "models_dev_paths.hpp"
#include "utils/abandonable_call.hpp"

#include "network/proxy_resolver.hpp"
#include "utils/free_memory.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

#include <cpr/cpr.h>
#include <cpr/ssl_options.h>

namespace fs = std::filesystem;

namespace acecode {

namespace {

constexpr const char* kModelsDevUrl = "https://models.dev/api.json";

struct RegistryState {
    std::mutex mu;
    std::shared_ptr<const ModelsDevArchive> archive = std::make_shared<const ModelsDevArchive>();
    // 正在被谁用着的展开结果;没人用就随它释放。
    std::weak_ptr<const nlohmann::json> expanded;
    RegistrySource source;
    unsigned long long generation = 0;
};

std::shared_ptr<RegistryState> registry_state() {
    // The process and an in-flight network refresh share this data, never a host.
    static const auto state = std::make_shared<RegistryState>();
    return state;
}

bool install_candidate(const std::shared_ptr<RegistryState>& state,
                       nlohmann::json candidate, const std::string& source_url);

std::optional<nlohmann::json> read_json_file(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return std::nullopt;
    std::ifstream ifs(path);
    if (!ifs.is_open()) return std::nullopt;
    try {
        nlohmann::json j;
        ifs >> j;
        return j;
    } catch (const std::exception& e) {
        LOG_ERROR(std::string("Failed to parse models.dev JSON at ") +
                  path_to_utf8(path) + ": " + e.what());
        return std::nullopt;
    }
}

void install(nlohmann::json registry, RegistrySource src) {
    auto archive = std::make_shared<const ModelsDevArchive>(registry);
    registry = nullptr;
    return_free_memory_to_system();
    auto state = registry_state();
    std::lock_guard<std::mutex> lk(state->mu);
    state->archive = std::move(archive);
    state->expanded.reset();
    state->source = std::move(src);
    ++state->generation;
}

} // namespace

bool validate_registry_schema(const nlohmann::json& registry) {
    if (!registry.is_object() || registry.empty()) return false;
    for (auto it = registry.begin(); it != registry.end(); ++it) {
        const auto& provider = it.value();
        if (!provider.is_object()) continue;
        auto models_it = provider.find("models");
        if (models_it == provider.end()) continue;
        if (models_it->is_object() && !models_it->empty()) return true;
        if (models_it->is_array() && !models_it->empty()) return true;
    }
    return false;
}

void initialize_registry(const AppConfig& cfg, const std::string& argv0_dir) {
    reload_registry_from_disk(cfg, argv0_dir);
}

void reload_registry_from_disk(const AppConfig& cfg, const std::string& argv0_dir) {
    const auto bundled_seed = find_models_dev_dir(argv0_dir);
    if (cfg.models_dev.user_override_path.has_value() &&
        !cfg.models_dev.user_override_path->empty()) {
        fs::path p = path_from_utf8(*cfg.models_dev.user_override_path);
        auto parsed = read_json_file(p);
        if (parsed) {
            if (!validate_registry_schema(*parsed)) {
                LOG_ERROR("models.dev user override at " + path_to_utf8(p) +
                          " failed schema validation; treating as empty");
                install(nlohmann::json::object(),
                        RegistrySource{RegistrySource::Kind::Empty, path_to_utf8(p), std::nullopt, std::nullopt});
                return;
            }
            LOG_INFO("Loaded models.dev user override from " + path_to_utf8(p));
            install(std::move(*parsed),
                    RegistrySource{RegistrySource::Kind::UserOverride,
                                   path_to_utf8(p), std::nullopt, bundled_seed});
            return;
        }
        LOG_WARN("models.dev user_override_path '" + path_to_utf8(p) +
                 "' is missing or unreadable; falling back to bundled snapshot");
    }

    auto seed = bundled_seed;
    if (seed) {
        fs::path api_path = path_from_utf8(*seed) / "api.json";
        auto parsed = read_json_file(api_path);
        if (parsed) {
            std::optional<nlohmann::json> manifest =
                read_json_file(path_from_utf8(*seed) / "MANIFEST.json");

            if (!validate_registry_schema(*parsed)) {
                LOG_ERROR("Bundled models.dev registry at " + path_to_utf8(api_path) +
                          " failed schema validation; treating as empty");
                install(nlohmann::json::object(),
                        RegistrySource{RegistrySource::Kind::Empty, path_to_utf8(api_path),
                                       std::move(manifest), seed});
                return;
            }
            LOG_INFO("Loaded bundled models.dev registry from " + path_to_utf8(api_path));
            install(std::move(*parsed),
                    RegistrySource{RegistrySource::Kind::Bundled, path_to_utf8(api_path),
                                   std::move(manifest), seed});
            return;
        }
    }

    LOG_WARN("models.dev registry not available (no user override, no bundled snapshot)");
    install(nlohmann::json::object(),
            RegistrySource{RegistrySource::Kind::Empty, "", std::nullopt, std::nullopt});
}

static bool refresh_registry_owned(const std::shared_ptr<RegistryState>& state,
                                   const network::ProxyOptions& proxy_opts) {
    cpr::Response r = cpr::Get(
        cpr::Url{kModelsDevUrl},
        network::build_ssl_options(proxy_opts),
        proxy_opts.proxies,
        proxy_opts.auth,
        cpr::Timeout{20000}
    );
    if (r.status_code != 200) {
        LOG_INFO("models.dev network refresh failed (status=" +
                 std::to_string(r.status_code) + "), keeping current snapshot");
        return false;
    }
    try {
        auto parsed = nlohmann::json::parse(r.text);
        if (!install_candidate(state, std::move(parsed), kModelsDevUrl)) {
            LOG_INFO("models.dev network response failed schema validation; keeping current snapshot");
            return false;
        }
        LOG_INFO("models.dev network refresh succeeded");
        return true;
    } catch (const std::exception& e) {
        LOG_INFO(std::string("models.dev network refresh parse error: ") + e.what());
        return false;
    }
}

bool refresh_registry_from_network() {
    return refresh_registry_owned(registry_state(), network::proxy_options_for(kModelsDevUrl));
}

void refresh_registry_in_background() {
    auto state = registry_state();
    auto proxy_opts = network::proxy_options_for(kModelsDevUrl);
    spawn_owned_detached("models-dev-refresh",
        [state = std::move(state), proxy_opts = std::move(proxy_opts)] {
            refresh_registry_owned(state, proxy_opts);
        });
}

std::shared_ptr<const nlohmann::json> current_registry() {
    return current_registry_snapshot().registry;
}

std::optional<nlohmann::json> current_provider_entry(const std::string& provider_id) {
    auto state = registry_state();
    std::shared_ptr<const ModelsDevArchive> archive;
    {
        std::lock_guard<std::mutex> lk(state->mu);
        archive = state->archive;
    }
    return archive->provider(provider_id);
}

RegistrySource current_registry_source() {
    auto state = registry_state();
    std::lock_guard<std::mutex> lk(state->mu);
    return state->source;
}

unsigned long long current_registry_generation() {
    auto state = registry_state();
    std::lock_guard<std::mutex> lk(state->mu);
    return state->generation;
}

RegistrySnapshot current_registry_snapshot() {
    auto state = registry_state();
    std::shared_ptr<const ModelsDevArchive> archive;
    RegistrySnapshot snapshot;
    {
        std::lock_guard<std::mutex> lk(state->mu);
        snapshot = {state->expanded.lock(), state->source, state->generation};
        archive = state->archive;
    }
    if (snapshot.registry) return snapshot;
    // 在锁外展开:要一百毫秒左右。
    snapshot.registry = std::make_shared<const nlohmann::json>(archive->all());
    std::lock_guard<std::mutex> lk(state->mu);
    if (state->generation == snapshot.generation) {
        if (auto shared = state->expanded.lock()) snapshot.registry = std::move(shared);
        else state->expanded = snapshot.registry;
    }
    return snapshot;
}

namespace {
bool install_candidate(const std::shared_ptr<RegistryState>& state,
                       nlohmann::json candidate, const std::string& source_url) {
    if (!validate_registry_schema(candidate)) return false;
    std::size_t provider_count = 0;
    std::size_t model_count = 0;
    for (auto it = candidate.begin(); it != candidate.end(); ++it) {
        if (!it->is_object()) continue;
        ++provider_count;
        const auto models = it->find("models");
        if (models != it->end() && (models->is_object() || models->is_array())) {
            model_count += models->size();
        }
    }
    // Match scripts/sync_models_dev.ps1. This threshold applies only to
    // network candidates; minimal local/user-override registries stay valid.
    if (provider_count < 50 || model_count < 1000) return false;
    auto archive = std::make_shared<const ModelsDevArchive>(candidate);
    candidate = nullptr;
    return_free_memory_to_system();
    std::lock_guard<std::mutex> lock(state->mu);
    state->archive = std::move(archive);
    state->expanded.reset();
    state->source = RegistrySource{RegistrySource::Kind::Network, source_url,
                                  state->source.manifest, state->source.seed_dir};
    ++state->generation;
    return true;
}

} // namespace

bool install_registry_refresh_candidate(nlohmann::json candidate,
                                        const std::string& source_url) {
    return install_candidate(registry_state(), std::move(candidate), source_url);
}

} // namespace acecode
