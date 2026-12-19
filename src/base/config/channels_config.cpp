#include "channels_config.hpp"

#include "config.hpp"
#include "config_mutation.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <fstream>

namespace acecode {

void load_channels_config_json(const nlohmann::json& j, ChannelsConfig& out) {
    if (!j.is_object()) return;
    if (const auto it = j.find("verbose"); it != j.end() && it->is_boolean()) out.verbose = it->get<bool>();
}

nlohmann::json channels_config_to_json(const ChannelsConfig& cfg) {
    nlohmann::json j = nlohmann::json::object();
    if (cfg.verbose) j["verbose"] = true;
    return j;
}

void reload_channels_config(AppConfig& live, const std::string& config_path) {
    const auto path = config_path.empty() ? path_from_utf8(get_acecode_dir()) / "config.json"
                                          : path_from_utf8(config_path);
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    const auto j = nlohmann::json::parse(in, nullptr, false);
    if (!j.is_object()) return;
    ChannelsConfig channels;
    if (j.contains("channels")) load_channels_config_json(j["channels"], channels);
    live.channels = channels;
}

bool save_channels_verbose(AppConfig& live, bool verbose, const std::string& config_path, std::string* error) {
    const auto result = mutate_config(
        [verbose](AppConfig& cfg, std::string&) {
            if (cfg.channels.verbose == verbose) return false;
            cfg.channels.verbose = verbose;
            return true;
        },
        config_path, &live);
    if (!result.ok) {
        if (error) *error = result.error;
        return false;
    }
    live.channels.verbose = verbose;
    return true;
}

} // namespace acecode
