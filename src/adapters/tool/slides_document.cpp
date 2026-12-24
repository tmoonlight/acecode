#include "slides_document.hpp"

#include "slides/pptx_check.hpp"

#include <utility>

namespace acecode {

bool is_slides_path(const std::string& path) { return lowercase_extension(path) == ".pptx"; }

SlidesUpdate update_slides_file(const SlidesUpdateRequest& request) {
    const bool tag_languages = request.tag_languages;
    return update_document_file({request.path, request.expected_revision, request.change,
        [tag_languages](std::string next, const std::string& current) {
            auto prepared = slides::prepare_for_save(std::move(next), current, tag_languages);
            return PreparedDocument{std::move(prepared.bytes), std::move(prepared.problems), std::move(prepared.error)};
        },
        request.before_write, true});
}

} // namespace acecode
