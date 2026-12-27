#include "linux_web_engine_policy.hpp"

namespace acecode::desktop {

LinuxWebEngine parse_linux_web_engine(const std::string& value) {
    if (value == "chromium") return LinuxWebEngine::Chromium;
    if (value == "webkitgtk") return LinuxWebEngine::WebKitGtk;
    return LinuxWebEngine::Auto;
}

LinuxWebEngine effective_linux_web_engine(const std::string& configured,
                                          const std::string& environment) {
    return parse_linux_web_engine(environment.empty() ? configured : environment);
}

bool is_known_too_old_chromium(const nlohmann::json& state,
                               const ChromiumExecutable& executable) {
    const auto known = state.find(kChromiumTooOldStateKey);
    if (known == state.end() || !known->is_object()) return false;
    const auto entry = known->find(executable.path);
    if (entry == known->end() || !entry->is_object()) return false;
    const auto matches = [&entry](const char* key, std::int64_t expected) {
        const auto value = entry->find(key);
        return value != entry->end() && value->is_number_integer() &&
            value->get<std::int64_t>() == expected;
    };
    // 最低版本以后调高时,旧记录仍然成立;调低时要重新试。
    const auto minimum = entry->find("minimum");
    return matches("size", executable.size) && matches("modified_at", executable.modified_at) &&
        minimum != entry->end() && minimum->is_number_integer() &&
        minimum->get<int>() <= kMinimumChromiumVersion;
}

void remember_too_old_chromium(nlohmann::json& state,
                               const ChromiumExecutable& executable,
                               const std::string& version) {
    auto& known = state[kChromiumTooOldStateKey];
    if (!known.is_object()) known = nlohmann::json::object();
    known[executable.path] = {
        {"size", executable.size},
        {"modified_at", executable.modified_at},
        {"version", version},
        {"minimum", kMinimumChromiumVersion},
    };
}

} // namespace acecode::desktop
