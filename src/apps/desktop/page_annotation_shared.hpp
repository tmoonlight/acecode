#pragma once

#include <string>

namespace acecode::desktop {

// 被批注的网页里和主界面(文件、网页、幻灯片、Word、Excel 预览的批注)共用的东西。
// 只有 web/src 里那一份,编译时嵌进来,见 cmake/acecode_layer_libraries.cmake。

// styles/annotations.css 和 styles/slide-controls.css,写成一个 JS 字符串字面量。
const std::string& page_annotation_shared_styles();
// lib/annotationBubble.js,写成一个返回模块内容的 JS 表达式。
const std::string& page_annotation_bubble_module();

} // namespace acecode::desktop
