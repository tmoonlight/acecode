#include "engine_parsers.hpp"

#include "html_scan.hpp"
#include "html_utils.hpp"

#include <string>
#include <utility>
#include <vector>

namespace acecode::web_search {
namespace {

using namespace html_scan;
using View = std::string_view;

bool starts_with(View text, View prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

bool absolute_http(View url) {
    return starts_with(url, "https://") || starts_with(url, "http://");
}

// 结果页切块:每块从一个结果容器的开始标签到下一个容器为止。
std::vector<View> blocks(View html, const std::function<bool(const Tag&)>& container) {
    const auto starts = tag_starts(html, container);
    std::vector<View> out;
    for (std::size_t i = 0; i < starts.size(); ++i) {
        const auto end = i + 1 < starts.size() ? starts[i + 1] : html.size();
        out.push_back(html.substr(starts[i], end - starts[i]));
    }
    return out;
}

// 块里第一个 class 满足 match 的元素的纯文本(任意标签名)。
std::string text_of_first(View block, const std::function<bool(View)>& match) {
    std::size_t pos = 0;
    Element element{};
    if (!find_element_if(block, pos, [&match](const Tag& tag) {
            return any_class(tag.attributes, match);
        }, element)) {
        return {};
    }
    return plain_text(element.content);
}

// 块的开始标签的属性(块总是从容器的开始标签起)。
View opening_attributes(View block) {
    std::size_t pos = 0;
    Tag tag{};
    return next_tag(block, pos, tag) ? tag.attributes : View{};
}

} // namespace

void visit_baidu_results(View html, const std::function<bool(SearchHit)>& visit) {
    const auto container = [](const Tag& tag) {
        return tag.name == "div" && has_class(tag.attributes, "result") &&
               has_class(tag.attributes, "c-container");
    };
    for (const auto block : blocks(html, container)) {
        const auto url = html_decode_entities(attr(opening_attributes(block), "mu"));
        if (!absolute_http(url)) continue;
        const auto heading = first_element(block, "h3");
        SearchHit hit;
        hit.title = plain_text(heading.content);
        hit.url = url;
        // 摘要的 class 带构建哈希后缀(summary-text_15QGa),按前缀认;旧版页面是 c-abstract。
        hit.snippet = text_of_first(block, [](View word) {
            return starts_with(word, "summary-text") || word == "c-abstract" ||
                   starts_with(word, "content-right");
        });
        hit.backend_name = "baidu";
        if (!visit(std::move(hit))) return;
    }
}

void visit_sogou_results(View html, const std::function<bool(SearchHit)>& visit) {
    const auto container = [](const Tag& tag) {
        return tag.name == "div" && has_class(tag.attributes, "vrwrap");
    };
    for (const auto block : blocks(html, container)) {
        const auto heading = first_element(block, "h3");
        if (heading.content.empty()) continue;  // 「大家还在搜」之类的提示块
        const auto anchor = first_element(heading.content, "a");
        auto url = html_decode_entities(attr(anchor.attributes, "href"));
        if (!absolute_http(url) || url.find("sogou.com/link") != std::string::npos) {
            url.clear();
            std::size_t pos = 0;
            Tag tag{};
            while (url.empty() && next_tag(block, pos, tag)) {
                if (!tag.closing) url = html_decode_entities(attr(tag.attributes, "data-url"));
            }
        }
        if (!absolute_http(url)) continue;
        SearchHit hit;
        hit.title = plain_text(anchor.content.empty() ? heading.content : anchor.content);
        hit.url = std::move(url);
        // 两种模板:React 卡片的摘要在 clamp2 / *__summary_* 里,struct 模板在 space-txt 里。
        hit.snippet = text_of_first(block, [](View word) {
            return word == "space-txt" || starts_with(word, "clamp") ||
                   word.find("__summary") != View::npos || word == "star-wiki";
        });
        hit.backend_name = "sogou";
        if (!visit(std::move(hit))) return;
    }
}

} // namespace acecode::web_search
