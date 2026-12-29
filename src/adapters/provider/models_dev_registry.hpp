#pragma once

#include "config/config.hpp"

#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace acecode {

// Where the in-memory registry came from. `manifest` is populated only when the
// snapshot came from `<seed>/api.json` and `<seed>/MANIFEST.json` was readable.
struct RegistrySource {
    enum class Kind { Empty, Bundled, UserOverride, Network };
    Kind kind = Kind::Empty;
    std::string path_or_url;            // file path for Bundled/UserOverride, URL for Network
    std::optional<nlohmann::json> manifest;
    std::optional<std::string> seed_dir; // populated for Bundled
};

// One atomic generation of the registry and its provenance. Callers that need
// consistent serialization must retain this value instead of reading the
// registry/source separately across a possible refresh.
struct RegistrySnapshot {
    std::shared_ptr<const nlohmann::json> registry;
    RegistrySource source;
    unsigned long long generation = 0;
};

// Load the registry once according to AppConfig. Order: user_override_path →
// bundled api.json (via find_models_dev_dir) → empty. Network fetch is NEVER
// performed by this function — call refresh_registry_from_network() explicitly.
//
// Performs minimal validation: top-level must be a JSON object containing at
// least one provider that has a non-empty `models` field. Validation failure
// logs ERROR but still returns a non-null registry pointer wrapping an empty
// object so call sites can keep working.
//
// `argv0_dir` is forwarded to find_models_dev_dir(); empty disables that lookup.
void initialize_registry(const AppConfig& cfg, const std::string& argv0_dir);

// Force re-load from disk using the same logic as initialize_registry().
void reload_registry_from_disk(const AppConfig& cfg, const std::string& argv0_dir);

// Refresh from https://models.dev/api.json. Result lives in memory only — never
// written to disk. Returns true on success (registry updated), false on any
// failure (registry untouched).
bool refresh_registry_from_network();
// Captures the registry and proxy configuration before launching owned work.
void refresh_registry_in_background();

// Validate and atomically install a refresh candidate. Invalid candidates leave
// the current registry untouched. The network path uses this same seam so tests
// can prove refresh failure safety without external HTTP.
bool install_registry_refresh_candidate(nlohmann::json candidate,
                                        const std::string& source_url);

// The whole registry. Always non-null after initialize_registry() ran. Expanding it
// takes about 0.1 s and 40 MB, so drop the pointer when done and never keep it around;
// callers that hold it at the same time share one copy.
std::shared_ptr<const nlohmann::json> current_registry();

// One provider of the current registry, by id (case-insensitive). Prefer this to
// current_registry(): only this provider is expanded.
std::optional<nlohmann::json> current_provider_entry(const std::string& provider_id);

// Provenance of the currently-loaded registry.
RegistrySource current_registry_source();

// Atomically capture registry, source, and monotonic generation of one load. The
// shared registry remains alive across later refreshes.
RegistrySnapshot current_registry_snapshot();

// Generation of the current registry, without expanding it.
unsigned long long current_registry_generation();

// Apply minimal schema validation. Returns true when the JSON is acceptable
// (top-level object, at least one provider with a non-empty `models` field).
bool validate_registry_schema(const nlohmann::json& registry);

} // namespace acecode
