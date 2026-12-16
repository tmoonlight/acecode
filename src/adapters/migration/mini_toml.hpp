#pragma once

// 迁移读 Codex 的 config.toml 用的 TOML 子集解析器:表头 [a.b] / [[a]]、带点与带引号的键、
// 四种字符串、整数 / 浮点 / 布尔、数组(可跨行)、行内表;日期按原文当字符串。
// 只读配置、不写回,所以解析不了的行记一条警告后跳过,不让整份配置作废。

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace acecode::migration {

nlohmann::json parse_toml_document(const std::string& text,
                                   std::vector<std::string>* warnings = nullptr);

} // namespace acecode::migration
