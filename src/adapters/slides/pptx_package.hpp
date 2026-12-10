#pragma once

// 一份 .pptx(zip 包)在内存里的读写。
//
// 保存时没改过的部件连压缩后的数据都原样搬过去,只有 write() 过的重新压缩;
// 所以「改一个字」之后,包里其余部件与原文件逐字节相同。

#include "xml_spans.hpp"

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace acecode::slides {

struct Relationship {
    std::string id;
    std::string type;
    std::string target;  // 内部关系已解析成包内路径(ppt/…),外部关系保持原文
    bool external = false;
};

class PptxPackage {
    struct OpenKey {}; // 只有 open() 能构造

public:
    explicit PptxPackage(OpenKey) {}

    // 打不开、加密、条目过多或解压后过大时返回空指针,error 写原因。
    static std::unique_ptr<PptxPackage> open(std::string bytes, std::string* error = nullptr);
    // 同样的读法,但不要求是 PPT(图表里内嵌的 xlsx)。
    static std::unique_ptr<PptxPackage> open_archive(std::string bytes, std::string* error = nullptr);

    bool has(const std::string& part) const;
    std::vector<std::string> parts() const;
    std::optional<std::string> read(const std::string& part) const;
    void write(const std::string& part, std::string content); // 内容与现在相同时什么都不做
    void remove(const std::string& part);
    bool changed() const { return !written_.empty() || !removed_.empty(); }

    // 生成新的包。没有任何改动时返回打开时的原字节。
    std::optional<std::string> save(std::string* error = nullptr) const;

    // 部件的关系表。关系文件不存在时为空。
    std::vector<Relationship> relationships(const std::string& part) const;
    // 放映顺序的页面部件名(ppt/slides/slideN.xml)。
    std::vector<std::string> slides() const;
    // 部件里一张按先后顺序列出的表(母版、版式、页面)指向的部件;指向不明的是空串。
    std::vector<std::string> listed(const std::string& part, std::string_view list, std::string_view item) const;
    std::string presentation_part() const;

private:
    std::string source_;
    std::map<std::string, std::size_t> sizes_;       // 原包里的条目 → 解压后大小
    std::vector<std::string> order_;                 // 原包里的条目顺序
    std::map<std::string, std::string> written_;
    std::map<std::string, bool> removed_;
    mutable std::map<std::string, std::string> cache_;
    mutable std::shared_ptr<void> reader_;           // 读原包用的 zip 句柄,第一次读时打开
};

// 用给定的部件拼一个新的 zip 包,顺序照给的来([Content_Types].xml 要放第一个)。失败返回空串。
std::string make_package(const std::vector<std::pair<std::string, std::string>>& parts);

// 关系文件名:ppt/slides/slide1.xml → ppt/slides/_rels/slide1.xml.rels
std::string relationships_part(const std::string& part);
// 关系里的 Target 相对于 part 解析成包内路径。越出包根返回空串。
std::string resolve_target(const std::string& part, std::string_view target);
// 反过来:从 part 指向 to 的相对写法。
std::string relative_target(const std::string& part, const std::string& to);

} // namespace acecode::slides
