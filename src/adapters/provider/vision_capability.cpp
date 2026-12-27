// src/provider/vision_capability.cpp
#include "vision_capability.hpp"

#include "config/model_provider_registry.hpp"

#include <algorithm>
#include <utility>

namespace acecode {

namespace {
constexpr const char* kVisionCapability = "vision";

bool available(const ModelProfile& profile) {
    return is_runtime_model_provider_enabled(profile.provider) && model_profile_has_vision(profile);
}
} // namespace

bool model_profile_has_vision(const ModelProfile& profile) {
    return std::find(profile.capabilities.begin(),
                     profile.capabilities.end(),
                     kVisionCapability) != profile.capabilities.end();
}

std::vector<ModelProfile> runtime_vision_profiles(const AppConfig& config) {
    std::vector<ModelProfile> out;
    // Provider 构造时的会话快照已经合并账号模型，工具注册时的实时配置没有。
    // 两条路径都查账号目录，按名称去重，账号模型只信任当前登录目录。
    const auto append = [&](const ModelProfile& profile) {
        if (!available(profile)) return;
        out.push_back(profile);
        if (profile.provider == "openai" && !profile.stream_timeout_ms) {
            out.back().stream_timeout_ms = config.openai.stream_timeout_ms;
        }
    };
    for (const auto& profile : config.saved_models) {
        if (profile.name.rfind("(acecode:", 0) != 0) append(profile);
    }
    if (config.desktop_catalog && config.desktop_catalog->access_token) {
        for (const auto& profile : config.desktop_catalog->profiles) append(profile);
    }
    return out;
}

bool has_any_runtime_vision_model(const AppConfig& config) {
    const auto& catalog = config.desktop_catalog;
    return std::any_of(config.saved_models.begin(), config.saved_models.end(),
                       [](const ModelProfile& profile) {
                           return profile.name.rfind("(acecode:", 0) != 0 && available(profile);
                       }) ||
           (catalog && catalog->access_token &&
            std::any_of(catalog->profiles.begin(), catalog->profiles.end(), available));
}

} // namespace acecode
