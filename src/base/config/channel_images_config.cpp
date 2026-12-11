#include "config.hpp"

#include <algorithm>

namespace acecode {

// 消息通道的图片消息设置。上限按字节,最小 16 KB(太小的上限什么图都发不出去)、最大 20 MB。
void load_channel_images_config_json(const nlohmann::json& j, ChannelImagesConfig& out) {
    if (!j.is_object()) return;
    if (const auto it = j.find("max_base64_bytes"); it != j.end() && it->is_number_integer()) {
        const auto value = it->get<long long>();
        out.max_base64_bytes = static_cast<std::size_t>(std::clamp<long long>(value, 16 * 1024, 20 * 1024 * 1024));
    }
    if (const auto it = j.find("browser"); it != j.end() && it->is_string()) out.browser = it->get<std::string>();
}

nlohmann::json channel_images_config_to_json(const ChannelImagesConfig& cfg) {
    const ChannelImagesConfig defaults;
    nlohmann::json j = nlohmann::json::object();
    if (cfg.max_base64_bytes != defaults.max_base64_bytes) j["max_base64_bytes"] = cfg.max_base64_bytes;
    if (!cfg.browser.empty()) j["browser"] = cfg.browser;
    return j;
}

} // namespace acecode
