#include "models_dev_archive.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>

#include <zlib.h>

namespace acecode {

namespace {

bool same_id(const std::string& left, const std::string& right) {
    return std::equal(left.begin(), left.end(), right.begin(), right.end(),
                      [](unsigned char a, unsigned char b) {
                          return std::tolower(a) == std::tolower(b);
                      });
}

} // namespace

ModelsDevArchive::ModelsDevArchive(const nlohmann::json& registry) {
    if (!registry.is_object()) return;
    entries_.reserve(registry.size());
    for (const auto& item : registry.items()) {
        Entry entry{item.key(), item.value().dump()};
        uLongf packed_size = compressBound(static_cast<uLong>(entry.data.size()));
        std::string packed(packed_size, '\0');
        if (compress2(reinterpret_cast<Bytef*>(packed.data()), &packed_size,
                      reinterpret_cast<const Bytef*>(entry.data.data()),
                      static_cast<uLong>(entry.data.size()), Z_BEST_SPEED) == Z_OK) {
            entry.text_size = entry.data.size();
            entry.data.assign(packed.data(), packed_size);
        }
        entries_.push_back(std::move(entry));
    }
}

nlohmann::json ModelsDevArchive::unpack(const Entry& entry) {
    if (entry.text_size == 0) return nlohmann::json::parse(entry.data);
    std::string text(entry.text_size, '\0');
    uLongf size = static_cast<uLongf>(text.size());
    if (uncompress(reinterpret_cast<Bytef*>(text.data()), &size,
                   reinterpret_cast<const Bytef*>(entry.data.data()),
                   static_cast<uLong>(entry.data.size())) != Z_OK ||
        size != text.size()) {
        LOG_ERROR("models.dev registry entry could not be unpacked: " + entry.id);
        return nlohmann::json::object();
    }
    return nlohmann::json::parse(text);
}

nlohmann::json ModelsDevArchive::all() const {
    auto registry = nlohmann::json::object();
    for (const auto& entry : entries_) registry[entry.id] = unpack(entry);
    return registry;
}

std::optional<nlohmann::json> ModelsDevArchive::provider(const std::string& provider_id) const {
    if (provider_id.empty()) return std::nullopt;
    for (const auto& entry : entries_) {
        if (!same_id(entry.id, provider_id)) continue;
        auto value = unpack(entry);
        if (value.is_object()) return value;
    }
    return std::nullopt;
}

} // namespace acecode
