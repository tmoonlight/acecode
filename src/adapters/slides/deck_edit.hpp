#pragma once

// 按一串 JSON 指令修改 PPT,给对话里的工具用(docs/slides.md 的「对话里改 PPT」)。

#include "pptx_package.hpp"

#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <vector>

namespace acecode::slides {

struct DeckEditOptions {
    // 读要插入的图片。路径怎么解析、能不能读由调用方决定;读不到返回 nullopt 并写 error。
    std::function<std::optional<std::string>(const std::string& path, std::string& error)> read_image;
};

struct DeckEditResult {
    bool ok = false;
    std::string error;                // 第几条指令、为什么不行
    std::vector<std::string> done;    // 每条指令做了什么
    std::vector<std::string> added;   // 新增或复制出来的页面的内容,让模型知道里面各对象的编号
};

// 依次执行;每条指令里的页码指的是执行到它那时的页码。有一条不行就整体算失败,调用方要丢弃 package。
DeckEditResult apply_deck_edits(PptxPackage& package, const nlohmann::json& edits, const DeckEditOptions& options);

// 指令的参数说明(JSON Schema),与实现放在一起,免得两边对不上。
nlohmann::json deck_edit_schema();

} // namespace acecode::slides
