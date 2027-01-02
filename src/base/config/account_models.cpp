#include "account_models.hpp"

#include <algorithm>
#include <utility>

namespace acecode {
namespace {
constexpr char kPrefix[] = "(acecode:";
} // namespace

std::string account_model_name(std::int64_t account, const std::string& model) {
    return kPrefix + std::to_string(account) + ") " + model;
}

bool is_account_model_name(const std::string& name) {
    return name.rfind(kPrefix, 0) == 0;
}

std::string model_label(const ModelProfile& profile) {
    return is_account_model_name(profile.name) ? profile.model + " (ACECode)"
        : profile.name + " (" + profile.provider + "/" + profile.model + ")";
}

std::vector<ModelProfile> available_models(const AppConfig& config) {
    auto models = config.saved_models;
    if (const auto& catalog = config.desktop_catalog)
        models.insert(models.end(), catalog->profiles.begin(), catalog->profiles.end());
    return models;
}

AppConfig with_account_models(AppConfig config) {
    config.saved_models = available_models(config);
    const auto& models = config.saved_models;
    auto& chosen = config.default_model_name;
    // Signed out, another account, or the service no longer offers it.
    if (is_account_model_name(chosen) && std::none_of(models.begin(), models.end(),
            [&chosen](const ModelProfile& entry) { return entry.name == chosen; })) chosen.clear();
    if (chosen.empty() && !models.empty() && is_account_model_name(models.front().name))
        chosen = models.front().name;
    return config;
}

} // namespace acecode
