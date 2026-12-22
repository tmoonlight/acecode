#pragma once

// Word 和 Excel 的修改指令共用的入参和结果。

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>

namespace acecode::documents {

struct DocumentEditOptions {
    std::string author = "ACECode"; // 批注署名
};

struct DocumentEditResult {
    bool ok = false;
    std::string error;              // 第几条指令、为什么不行
    std::vector<std::string> done;  // 每条指令做了什么
    std::string after;              // 改过的地方现在的内容(Word 是新编号)
    std::vector<std::string> warnings;
};

} // namespace acecode::documents
