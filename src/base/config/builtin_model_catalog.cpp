#include "builtin_model_catalog.hpp"
#include "config/config.hpp"
#include "utils/constants.hpp"

#include <algorithm>
#include <cctype>

namespace acecode {
namespace {

constexpr int kAceModelFallbackContextWindow = 250000;

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) {
                       return static_cast<char>(std::tolower(ch));
                   });
    return value;
}

std::string normalize_base_url(std::string value) {
    std::size_t start = 0;
    while (start < value.size() &&
           std::isspace(static_cast<unsigned char>(value[start]))) {
        ++start;
    }
    std::size_t end = value.size();
    while (end > start &&
           std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }
    value = value.substr(start, end - start);
    while (!value.empty() && value.back() == '/') value.pop_back();
    value = lower_ascii(value);
    if (value.rfind("https://", 0) == 0) {
        const auto slash = value.find('/', 8);
        if (slash != std::string::npos && value.compare(slash - 4, 4, ":443") == 0) {
            value.erase(slash - 4, 4);
        }
    }
    return value;
}

ModelEntry builtin_model(const std::string& id, const std::string& name) {
    ModelEntry model;
    model.id = id;
    model.name = name;
    model.context = kAceModelFallbackContextWindow;
    model.tool_call = true;
    model.attachment = true;
    return model;
}

ProviderEntry build_acemodel_provider() {
    ProviderEntry provider;
    provider.id = "acemodel";
    provider.name = "ACEModel";
    provider.env = {"ACEMODEL_API_KEY"};
    provider.base_url = constants::ACEMODEL_API_BASE_URL;
    provider.openai_compatible = true;
    provider.models = {
        builtin_model("moonlight", "Moonlight"),
        builtin_model("starrylight", "Starrylight"),
        builtin_model("aurora", "Aurora"),
    };
    return provider;
}

} // namespace

const ProviderEntry& acemodel_catalog_provider() {
    static const ProviderEntry provider = build_acemodel_provider();
    return provider;
}

bool is_acemodel_provider_id(const std::string& provider_id) {
    return lower_ascii(provider_id) == acemodel_catalog_provider().id;
}

const ModelEntry* find_acemodel_catalog_model(const std::string& model_id) {
    const std::string normalized = lower_ascii(model_id);
    const auto& models = acemodel_catalog_provider().models;
    const auto it = std::find_if(models.begin(), models.end(), [&](const ModelEntry& model) {
        return lower_ascii(model.id) == normalized;
    });
    return it == models.end() ? nullptr : &*it;
}

bool is_acemodel_base_url(const std::string& base_url) {
    const auto normalized = normalize_base_url(base_url);
    const auto& canonical = acemodel_catalog_provider().base_url;
    return (canonical.has_value() && normalized == normalize_base_url(*canonical)) ||
           normalized == normalize_base_url(DesktopCatalog::endpoint);
}

bool is_acemodel_request_url(const std::string& url, const std::string& endpoint_suffix) {
    if (lower_ascii(url.substr(0, 8)) != "https://") return false;
    const auto authority_end = url.find('/', 8);
    if (authority_end == std::string::npos) return false;
    const auto path_end = url.find_first_of("?#", authority_end);
    auto path = url.substr(authority_end, path_end - authority_end);
    if (path.size() < endpoint_suffix.size() ||
        path.compare(path.size() - endpoint_suffix.size(), endpoint_suffix.size(),
                     endpoint_suffix) != 0) return false;
    path.resize(path.size() - endpoint_suffix.size());
    return is_acemodel_base_url(url.substr(0, authority_end) + path);
}

} // namespace acecode
