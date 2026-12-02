#pragma once

// 百度、搜狗网页结果页 → 搜索结果,按页面顺序回调。结构取自真实结果页(测试夹具
// tests/fixtures/web_search/ 由真实页面裁剪而来)。

#include "backend.hpp"

#include <functional>
#include <string_view>

namespace acecode::web_search {

// 百度:只取 class 同时含 result 与 c-container 的块(result-op 是百科卡片、相关搜索等,
// 它的 mu 是假地址);地址取 mu(真实地址),不输出 baidu.com/link 跳转链。
void visit_baidu_results(std::string_view html, const std::function<bool(SearchHit)>& visit);

// 搜狗:class 含 vrwrap 的块里有 <h3> 的才是结果(没有 <h3> 的是「大家还在搜」等提示块);地址取标题链接(不是 /link 跳转链时),
// 否则取块里的 data-url。
void visit_sogou_results(std::string_view html, const std::function<bool(SearchHit)>& visit);

} // namespace acecode::web_search
