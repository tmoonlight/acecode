#include "page_annotation_shared.hpp"

#include <cstddef>

#include <nlohmann/json.hpp>

namespace acecode {
// 由 cmake/acecode_bin2cpp.cmake 生成。
const unsigned char* page_annotation_css_data();
std::size_t page_annotation_css_size();
const unsigned char* page_annotation_controls_css_data();
std::size_t page_annotation_controls_css_size();
const unsigned char* page_annotation_bubble_js_data();
std::size_t page_annotation_bubble_js_size();
} // namespace acecode

namespace acecode::desktop {
namespace {

// Windows 检出的文件可能是 CRLF。
std::string embedded_text(const unsigned char* data, std::size_t size) {
    std::string text;
    text.reserve(size);
    for (std::size_t index = 0; index < size; ++index) {
        if (data[index] != '\r') text.push_back(static_cast<char>(data[index]));
    }
    return text;
}

// 去掉行首的 export,模块就成了可以直接执行的普通脚本。
std::string without_exports(const std::string& module) {
    static const std::string keyword = "\nexport ";
    std::string script = "\n" + module;
    for (auto at = script.find(keyword); at != std::string::npos; at = script.find(keyword, at + 1)) {
        script.erase(at + 1, keyword.size() - 1);
    }
    return script;
}

} // namespace

const std::string& page_annotation_shared_styles() {
    static const std::string styles = nlohmann::json(
        embedded_text(page_annotation_controls_css_data(), page_annotation_controls_css_size()) +
        embedded_text(page_annotation_css_data(), page_annotation_css_size())).dump();
    return styles;
}

const std::string& page_annotation_bubble_module() {
    static const std::string expression = "(() => {" +
        without_exports(embedded_text(page_annotation_bubble_js_data(), page_annotation_bubble_js_size())) +
        "return {path:ANNOTATION_BUBBLE_PATH, size:ANNOTATION_BUBBLE_SIZE, place:placeAnnotationMarks};})()";
    return expression;
}

} // namespace acecode::desktop
