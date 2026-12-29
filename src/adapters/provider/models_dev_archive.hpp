#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace acecode {

// 模型目录的压缩存放。整份展开后常驻要四十多兆,每个项目的后台服务各一份,而平时
// 只查其中一个厂商;所以按厂商压缩着放(一共不到一兆),用到哪个展开哪个。
class ModelsDevArchive {
public:
    ModelsDevArchive() = default;
    explicit ModelsDevArchive(const nlohmann::json& registry);

    nlohmann::json all() const;
    // 厂商 id 不分大小写。没有这个厂商、或者它不是对象时为空。
    std::optional<nlohmann::json> provider(const std::string& provider_id) const;

private:
    struct Entry {
        std::string id;
        std::string data;
        std::size_t text_size = 0;  // 0:data 就是原文
    };
    static nlohmann::json unpack(const Entry& entry);

    std::vector<Entry> entries_;
};

} // namespace acecode
