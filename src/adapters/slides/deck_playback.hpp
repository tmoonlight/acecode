#pragma once

// 放映要用的:每页怎么切换、有哪些动画、按什么次序。

#include "pptx_package.hpp"

#include <nlohmann/json_fwd.hpp>

namespace acecode::slides {

// 每页一项:
//   {part, hidden, transition: {kind, attributes, duration, click, after} | null, steps: [{auto, effects: [...]}]}
// 一步是一次单击要播的全部动画;auto 的那步进入这一页就开始。时间一律是毫秒,从这一步开始算起。
// 一个动画是 {shape, paragraphs?: [首, 末], part?, start, kind, behaviors, ...},behaviors 是文件里写的
// 「某个属性怎么变」,原样交给网页解释(web/src/lib/slides/playback.js),这里不认具体效果。
// 只看主序列:点某个对象才触发的动画不播,那些对象一直显示。
nlohmann::json deck_playback(const PptxPackage& package);

} // namespace acecode::slides
