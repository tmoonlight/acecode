#pragma once

// 一份 .pptx 在内存里的读写。包本身怎么读写在 ooxml/package.hpp,这里只加 PPT 才有的部分。

#include "ooxml/package.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace acecode::slides {

using namespace acecode::ooxml;

class PptxPackage : public Package {
public:
    explicit PptxPackage(OpenKey key) : Package(key) {}

    // 打不开、加密、不是 PPT 时返回空指针,error 写原因。
    static std::unique_ptr<PptxPackage> open(std::string bytes, std::string* error = nullptr);

    // 放映顺序的页面部件名(ppt/slides/slideN.xml)。
    std::vector<std::string> slides() const;
    std::string presentation_part() const;
};

// 给缺声明的元素补上命名空间声明;文档里没有的前缀按 a / p / r 的惯用含义补。
std::string declare_prefixes(std::string xml);

} // namespace acecode::slides
