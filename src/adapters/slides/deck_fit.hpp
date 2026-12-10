#pragma once

// 文字装不装得下的估算。后台没有排版引擎,模型也看不到画面,只能按字号和字宽粗算,
// 明显超出时给一句提醒。宁可漏报,不要对着正常的页面乱报。

#include "deck_model.hpp"

#include <string>

namespace acecode::slides {

// 装得下(或算不准)返回空串;否则一句英文,写清需要多高、现在多高。
std::string overflow_warning(const PptxPackage& package, const SlideModel& slide, const ShapeInfo& shape);

} // namespace acecode::slides
