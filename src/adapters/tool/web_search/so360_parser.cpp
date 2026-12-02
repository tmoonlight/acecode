#include "so360_parser.hpp"

#include "html_scan.hpp"
#include "html_utils.hpp"

#include <utility>

namespace acecode::web_search {

void visit_so360_results(std::string_view html, const std::function<bool(SearchHit)>& visit) {
    using namespace html_scan;
    std::size_t pos = 0;
    Element item{};
    while (find_element(html, pos, "li", "res-list", item)) {
        if (!first_element(item.content, "div", "g-mohe").attributes.empty()) continue;
        const auto heading = first_element(item.content, "h3");
        const auto anchor = first_element(heading.content, "a");
        auto url = attr(anchor.attributes, "data-mdurl");
        if (url.empty()) url = attr(anchor.attributes, "href");
        if (url.empty()) continue;
        auto description = first_element(item.content, "p", "res-desc");
        if (description.content.empty()) {
            description = first_element(item.content, "div", "res-comm-con");
        }
        SearchHit hit;
        hit.title = plain_text(anchor.content);
        hit.url = html_decode_entities(url);
        hit.snippet = plain_text(description.content);
        hit.backend_name = "so360";
        if (!visit(std::move(hit))) break;
    }
}

} // namespace acecode::web_search
