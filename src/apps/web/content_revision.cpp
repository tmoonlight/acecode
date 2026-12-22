#include "content_revision.hpp"

#include <cstdint>
#include <string_view>

namespace acecode::web {
namespace {

using nlohmann::json;

void mix_text(std::uint64_t& hash, std::string_view text) {
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL; // FNV-1a 64
    }
    hash ^= 0xFF; // 分隔相邻的两段,"ab"+"c" 与 "a"+"bc" 不能算成一样
    hash *= 1099511628211ULL;
}

void mix_json(std::uint64_t& hash, const json& value) {
    if (value.is_object()) {
        mix_text(hash, "{");
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (it.key() == "timestamp_ms") continue;
            mix_text(hash, it.key());
            mix_json(hash, it.value());
        }
        mix_text(hash, "}");
    } else if (value.is_array()) {
        mix_text(hash, "[");
        for (const auto& item : value) mix_json(hash, item);
        mix_text(hash, "]");
    } else if (value.is_string()) {
        mix_text(hash, value.get_ref<const std::string&>());
    } else {
        mix_text(hash, value.dump());
    }
}

} // namespace

std::string content_revision(const json& body) {
    std::uint64_t hash = 14695981039346656037ULL;
    mix_json(hash, body);
    static const char* const digits = "0123456789abcdef";
    std::string out(16, '0');
    for (int index = 15; index >= 0; --index, hash >>= 4) out[index] = digits[hash & 0xF];
    return out;
}

} // namespace acecode::web
