#include "edit_params.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace acecode::ooxml::edit {
namespace {

constexpr double kMaxNumber = 100000;

} // namespace

void fail(std::string message) { throw EditError{std::move(message)}; }

bool present(const json& edit, const char* name) { return edit.contains(name) && !edit[name].is_null(); }

std::string text_param(const json& edit, const char* name) {
    if (!present(edit, name)) fail(std::string(name) + " is required");
    if (!edit[name].is_string()) fail(std::string(name) + " must be a string");
    return edit[name].get<std::string>();
}

std::string optional_text(const json& edit, const char* name) {
    return present(edit, name) ? text_param(edit, name) : std::string{};
}

double number_param(const json& edit, const char* name) {
    if (!present(edit, name)) fail(std::string(name) + " is required");
    if (!edit[name].is_number()) fail(std::string(name) + " must be a number");
    const auto value = edit[name].get<double>();
    if (!std::isfinite(value) || std::abs(value) > kMaxNumber) fail(std::string(name) + " is out of range");
    return value;
}

double number_or(const json& edit, const char* name, double fallback) {
    return present(edit, name) ? number_param(edit, name) : fallback;
}

int whole_param(const json& edit, const char* name) {
    if (!present(edit, name)) fail(std::string(name) + " is required");
    if (!edit[name].is_number()) fail(std::string(name) + " must be a whole number");
    const auto value = edit[name].get<double>(); // 形状编号可能很大,不受像素范围限制
    if (value != std::floor(value) || std::abs(value) > 2147483647.0) fail(std::string(name) + " must be a whole number");
    return static_cast<int>(value);
}

std::string color_param(const json& edit, const char* name) {
    auto value = text_param(edit, name);
    if (!value.empty() && value.front() == '#') value.erase(0, 1);
    const bool hex = value.size() == 6 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
    if (!hex) fail(std::string(name) + " must look like \"#1F4E79\"");
    std::transform(value.begin(), value.end(), value.begin(),
                   [](char c) { return c >= 'a' ? static_cast<char>(c - 'a' + 'A') : c; });
    return value;
}

std::optional<bool> flag_param(const json& edit, const char* name) {
    if (!present(edit, name)) return std::nullopt;
    if (!edit[name].is_boolean()) fail(std::string(name) + " must be true or false");
    return edit[name].get<bool>();
}

std::vector<std::string> texts_param(const json& edit, const char* name) {
    std::vector<std::string> out;
    if (!present(edit, name)) return out;
    if (!edit[name].is_array()) fail(std::string(name) + " must be a list");
    for (const auto& item : edit[name]) {
        if (item.is_string()) out.push_back(item.get<std::string>());
        else if (item.is_number()) out.push_back(item.dump());
        else if (item.is_null()) out.emplace_back();
        else fail(std::string(name) + " must be a list of texts");
    }
    return out;
}

} // namespace acecode::ooxml::edit
