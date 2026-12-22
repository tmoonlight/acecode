#include "pptx_package.hpp"

namespace acecode::slides {

std::unique_ptr<PptxPackage> PptxPackage::open(std::string bytes, std::string* error) {
    auto package = std::make_unique<PptxPackage>(OpenKey{});
    std::string problem;
    if (!package->load(std::move(bytes), &problem)) {
        if (error) *error = problem == "not a valid package" ? "not a valid pptx package" : std::move(problem);
        return nullptr;
    }
    if (!package->has("[Content_Types].xml") || package->presentation_part().empty()) {
        if (error) *error = "not a presentation";
        return nullptr;
    }
    return package;
}

std::string PptxPackage::presentation_part() const { return main_part("presentation"); }

std::vector<std::string> PptxPackage::slides() const {
    return listed(presentation_part(), "sldIdLst", "sldId");
}

std::string declare_prefixes(std::string xml) {
    return ooxml::declare_prefixes(std::move(xml), {
        {"a", "http://schemas.openxmlformats.org/drawingml/2006/main"},
        {"p", "http://schemas.openxmlformats.org/presentationml/2006/main"},
        {"r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships"}});
}

} // namespace acecode::slides
