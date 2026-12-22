#pragma once

// 从一条 JSON 修改指令里读参数。PPT、Word、Excel 的指令共用。
//
// 参数不对或做不了时抛 EditError,由各格式的分发函数统一接住;调用方随后丢弃整个包。

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace acecode::ooxml::edit {

using nlohmann::json;

struct EditError {
    std::string message;
};
[[noreturn]] void fail(std::string message);

bool present(const json& edit, const char* name);
std::string text_param(const json& edit, const char* name);
std::string optional_text(const json& edit, const char* name);
double number_param(const json& edit, const char* name);
double number_or(const json& edit, const char* name, double fallback);
int whole_param(const json& edit, const char* name);
std::optional<bool> flag_param(const json& edit, const char* name);
std::string color_param(const json& edit, const char* name);      // RRGGBB
std::vector<std::string> texts_param(const json& edit, const char* name); // 没给返回空表;数字也收

} // namespace acecode::ooxml::edit
