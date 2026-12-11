#pragma once

// 按一串 JSON 指令修改 PPT,给对话里的工具用(docs/slides.md 的「对话里改 PPT」)。

#include "pptx_package.hpp"

#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace acecode::slides {

struct DeckEditOptions {
    // 读要插入的图片。路径怎么解析、能不能读由调用方决定;读不到返回 nullopt 并写 error。
    std::function<std::optional<std::string>(const std::string& path, std::string& error)> read_image;
    // 编辑器粘贴:copy_shape 的 slide 和 shapes 指的是复制那一刻的内容(可以是另一份 PPT,或已经剪掉),to 是本份的页码。
    const PptxPackage* copied_from = nullptr;
};

struct DeckEditResult {
    bool ok = false;
    std::string error;                // 第几条指令、为什么不行
    std::vector<std::string> done;    // 每条指令做了什么
    std::vector<std::string> added;   // 新增或复制出来的页面的内容,让模型知道里面各对象的编号;全部执行完后按最终页码写
    std::vector<std::string> added_parts; // 新增或复制出来的页面部件,执行过程中记下
    std::vector<int> created;         // 最后一条加出来的对象编号,编辑器据此选中它们
    std::vector<std::string> warnings; // 文字多半装不下之类,不影响保存
    std::vector<std::pair<std::string, int>> texts; // 改过文字的对象(页面部件、编号),最后统一估算装不装得下
};

// 依次执行;每条指令里的页码指的是执行到它那时的页码。有一条不行就整体算失败,调用方要丢弃 package。
DeckEditResult apply_deck_edits(PptxPackage& package, const nlohmann::json& edits, const DeckEditOptions& options);

// 指令的参数说明(JSON Schema),与实现放在一起,免得两边对不上。
nlohmann::json deck_edit_schema();

} // namespace acecode::slides
