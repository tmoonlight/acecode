#include "models_dev_catalog_cache.hpp"

#include "models_dev_registry.hpp"
#include "utils/free_memory.hpp"

#include <algorithm>
#include <mutex>
#include <optional>

namespace acecode {

namespace {

struct CatalogCache {
    std::optional<unsigned long long> generation;  // providers 是从哪一代 registry 建的
    std::vector<ProviderEntry> providers;
    unsigned long long version = 0;
};

std::mutex& cache_mutex() {
    static std::mutex m;
    return m;
}

CatalogCache& cache_storage() {
    static CatalogCache c;
    return c;
}

const std::vector<ProviderEntry>& refresh_cache_if_stale() {
    std::lock_guard<std::mutex> lk(cache_mutex());
    auto& cache = cache_storage();
    if (cache.generation == current_registry_generation()) return cache.providers;
    auto current = current_registry_snapshot();
    cache.generation = current.generation;
    cache.providers = build_catalog(*current.registry);
    // 展开的整份目录只在建这张表时用一下。
    current.registry.reset();
    return_free_memory_to_system();
    std::sort(cache.providers.begin(), cache.providers.end(),
              [](const ProviderEntry& a, const ProviderEntry& b) {
                  return a.name < b.name;
              });
    ++cache.version;
    return cache.providers;
}

} // namespace

const std::vector<ProviderEntry>& all_providers() {
    return refresh_cache_if_stale();
}

std::vector<const ProviderEntry*> openai_compat_providers() {
    const auto& providers = all_providers();
    std::vector<const ProviderEntry*> out;
    out.reserve(providers.size());
    for (const auto& p : providers) {
        if (p.openai_compatible) out.push_back(&p);
    }
    return out;
}

const ProviderEntry* find_provider(const std::string& id) {
    for (const auto& p : all_providers()) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

unsigned long long catalog_version() {
    refresh_cache_if_stale();
    std::lock_guard<std::mutex> lk(cache_mutex());
    return cache_storage().version;
}

} // namespace acecode
