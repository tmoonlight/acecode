// 图片:插入、换进占位符、替换、裁剪。
#include "edit_common.hpp"

#include "ooxml/package_parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace acecode::slides::edit {
namespace {

constexpr double kWholePicture = 100000; // srcRect 的单位:千分之一个百分点

const std::vector<std::string_view> kPictureFillOrder{"blip", "srcRect", "tile", "stretch"};

struct PictureType {
    const char* extension;
    const char* content_type;
    double width;
    double height;
};

// 从文件头认图片格式和像素尺寸。只收 PowerPoint 各版本都能显示的三种。
std::optional<PictureType> picture_type(const std::string& bytes) {
    const auto at = [&bytes](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])); };
    const auto pair = [&at](std::size_t high, std::size_t low) { return static_cast<double>(at(high) << 8 | at(low)); };
    if (bytes.size() > 24 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) {
        return PictureType{"png", "image/png", pair(16, 17) * 65536 + pair(18, 19), pair(20, 21) * 65536 + pair(22, 23)};
    }
    if (bytes.size() > 10 && (bytes.compare(0, 6, "GIF87a") == 0 || bytes.compare(0, 6, "GIF89a") == 0)) {
        return PictureType{"gif", "image/gif", pair(7, 6), pair(9, 8)};
    }
    if (bytes.size() < 4 || at(0) != 0xFF || at(1) != 0xD8) return std::nullopt;
    for (std::size_t i = 2; i + 9 < bytes.size();) {
        if (at(i) != 0xFF) return std::nullopt;
        const auto marker = at(i + 1);
        if (marker == 0xFF) {
            ++i;
            continue;
        }
        const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
        if (frame) return PictureType{"jpeg", "image/jpeg", pair(i + 7, i + 8), pair(i + 5, i + 6)};
        i += 2 + static_cast<std::size_t>(at(i + 2) << 8 | at(i + 3));
    }
    return std::nullopt;
}

struct Crop {
    double left = 0, top = 0, right = 0, bottom = 0; // 切掉的比例,0 到 1
};

std::string crop_xml(const std::string& prefix, const Crop& crop) {
    std::string out = "<" + prefix + "srcRect";
    for (const auto& [name, value] : {std::pair{"l", crop.left}, std::pair{"t", crop.top}, std::pair{"r", crop.right}, std::pair{"b", crop.bottom}}) {
        const auto units = whole_text(value * kWholePicture);
        if (units != "0") out += " " + std::string(name) + "=\"" + units + "\"";
    }
    return out + "/>";
}

// 填满给定的框、不变形:多出来的边从两侧各切一半。
Crop cover(double picture_width, double picture_height, double box_width, double box_height) {
    Crop out;
    if (box_width <= 0 || box_height <= 0) return out;
    const double picture = picture_width / picture_height;
    const double box = box_width / box_height;
    if (picture > box) out.left = out.right = (1 - box / picture) / 2;
    else out.top = out.bottom = (1 - picture / box) / 2;
    return out;
}

// 图片放进包里、在这一页上建好关系,返回关系编号。
std::string store_picture(PptxPackage& package, std::size_t index, const std::string& bytes, const PictureType& type) {
    const auto media = next_part_name(package, std::string("ppt/media/image1.") + type.extension);
    package.write(media, bytes);
    add_extension_type(package, type.extension, type.content_type);
    return add_relationship(package, package.slides()[index],
                            "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image", media);
}

std::string picture_fill(const std::string& link, const Crop& crop) {
    return "<p:blipFill><a:blip r:embed=\"" + link + "\"/>" + crop_xml("a:", crop) + "<a:stretch><a:fillRect/></a:stretch></p:blipFill>";
}

constexpr const char* kPictureNamespaces =
    " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
    " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
    " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";

// 换进一个占位符或替换一张图片:位置大小不变,裁到填满。
Done place_picture(PptxPackage& package, const json& edit, const std::string& bytes, const PictureType& type) {
    const auto target = find_target(edit, package);
    require_plain(target);
    const auto& shape = *target.shape;
    if (!shape.rect) fail(target.where + " has no position");
    const auto crop = cover(type.width, type.height, shape.rect->w, shape.rect->h);
    const auto before = reachable_parts(package);
    const auto link = store_picture(package, slide_param(edit, package), bytes, type);
    const auto& doc = target.slide.doc;
    if (shape.kind == "picture") {
        const int fill = doc.child(shape.node, "blipFill");
        if (fill < 0) fail(target.where + " cannot be replaced");
        auto xml = picture_fill(link, crop);
        xml.insert(std::string("<p:blipFill").size(), kPictureNamespaces);
        write_node(package, target.slide, fill, std::move(xml));
        drop_unused_parts(package, target.slide, before);
        return target.where + ": picture replaced";
    }
    const int holder = shape.placeholder.empty() ? -1 : doc.descendant(shape.node, "ph");
    const bool takes_picture = shape.placeholder == "pic" || shape.placeholder == "content" || shape.placeholder == "obj";
    if (holder < 0 || !takes_picture) fail(target.where + " cannot hold a picture; leave shape out and give x and y instead");
    if (shape.text_body >= 0 && !body_text(doc, shape.text_body).empty()) fail(target.where + " already holds text");
    const int names = doc.descendant(shape.node, "cNvPr");
    const int frame = transform_node(doc, shape.node);
    write_node(package, target.slide, shape.node, "<p:pic" + std::string(kPictureNamespaces) + "><p:nvPicPr><p:cNvPr id=\"" +
        std::to_string(shape.id) + "\" name=\"" + xml_escape_attribute(doc.node(names).value("name")) +
        "\"/><p:cNvPicPr><a:picLocks noGrp=\"1\" noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr>" + node_xml(doc, holder) +
        "</p:nvPr></p:nvPicPr>" + picture_fill(link, crop) + "<p:spPr>" +
        (frame < 0 ? std::string{} : transform_xml("a:", *shape.rect)) + "</p:spPr></p:pic>");
    return target.where + ": picture placed";
}

} // namespace

Done add_picture(PptxPackage& package, const json& edit, const DeckEditOptions& options, DeckEditResult& result) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    const auto path = text_param(edit, "image");
    std::string error = "pictures cannot be read here";
    const auto bytes = options.read_image ? options.read_image(path, error) : std::nullopt;
    if (!bytes) fail(error);
    const auto type = picture_type(*bytes);
    if (!type || type->width <= 0 || type->height <= 0) fail("the picture is not a PNG, JPEG or GIF file");
    if (present(edit, "shape")) return place_picture(package, edit, *bytes, *type);
    // 只给一边时按原图比例算另一边。
    const double ratio = type->height / type->width;
    const double width = present(edit, "width") ? number_param(edit, "width")
        : present(edit, "height") ? number_param(edit, "height") / ratio : type->width;
    const double height = present(edit, "height") ? number_param(edit, "height") : width * ratio;
    if (width <= 0 || height <= 0) fail("width and height must be greater than 0");
    const ShapeRect rect{emu(number_param(edit, "x")), emu(number_param(edit, "y")), emu(width), emu(height)};
    const auto link = store_picture(package, index, *bytes, *type);
    const auto slide = open_slide(package, index);
    const int id = next_shape_id(slide);
    result.created = {id};
    append_shape(package, slide, "<p:pic><p:nvPicPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"Picture " +
        std::to_string(id - 1) + "\"/><p:cNvPicPr><a:picLocks noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr/></p:nvPicPr>" +
        picture_fill(link, {}) + "<p:spPr>" + transform_xml("a:", rect) + "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr></p:pic>");
    return "slide " + std::to_string(index + 1) + ": added picture, shape " + std::to_string(id);
}

Done crop_picture(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    require_plain(target);
    if (target.shape->kind != "picture") fail(target.where + " is not a picture");
    const auto& doc = target.slide.doc;
    const int fill = doc.child(target.shape->node, "blipFill");
    if (fill < 0 || !target.shape->rect) fail(target.where + " cannot be cropped");
    Crop old;
    if (const int source = doc.child(fill, "srcRect"); source >= 0) {
        const auto read = [&doc, source](const char* name) { return std::strtod(doc.node(source).value(name).c_str(), nullptr) / kWholePicture; };
        old = {read("l"), read("t"), read("r"), read("b")};
    }
    const auto side = [&edit](const char* name, double fallback) {
        const double value = present(edit, name) ? number_param(edit, name) / 100 : fallback;
        if (value < 0 || value >= 1) fail(std::string(name) + " must be from 0 to 99 percent");
        return value;
    };
    const Crop crop{side("crop_left", old.left), side("crop_top", old.top), side("crop_right", old.right), side("crop_bottom", old.bottom)};
    if (crop.left + crop.right > 0.99 || crop.top + crop.bottom > 0.99) fail("nothing of the picture would be left");
    const auto prefix = name_prefix(doc.node(doc.node(fill).children.empty() ? fill : doc.node(fill).children.front()));
    write_node(package, target.slide, fill,
               with_child(node_xml(doc, fill), kPictureFillOrder, {"srcRect"}, "srcRect", crop_xml(prefix, crop)));
    // 没给新的位置大小时,留下的部分在页面上不动、不缩放。旋转过的图片绕中心转,中心的移动也要跟着转。
    json step = edit;
    if (!present(edit, "width") && !present(edit, "height")) {
        const auto& rect = *target.shape->rect;
        const double full_width = rect.w / std::max(0.01, 1 - old.left - old.right);
        const double full_height = rect.h / std::max(0.01, 1 - old.top - old.bottom);
        const double width = full_width * (1 - crop.left - crop.right);
        const double height = full_height * (1 - crop.top - crop.bottom);
        const double dx = (crop.left - old.left) * full_width + (width - rect.w) / 2;
        const double dy = (crop.top - old.top) * full_height + (height - rect.h) / 2;
        const double angle = target.shape->rotation * 3.14159265358979323846 / 180;
        const double center_x = rect.x + rect.w / 2 + dx * std::cos(angle) - dy * std::sin(angle);
        const double center_y = rect.y + rect.h / 2 + dx * std::sin(angle) + dy * std::cos(angle);
        step["x"] = (center_x - width / 2) / kEmuPerPixel;
        step["y"] = (center_y - height / 2) / kEmuPerPixel;
        step["width"] = width / kEmuPerPixel;
        step["height"] = height / kEmuPerPixel;
    }
    step.erase("rotation");
    set_position(package, step);
    return target.where + ": cropped";
}

} // namespace acecode::slides::edit
