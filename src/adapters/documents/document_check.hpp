#pragma once

// 存盘前的检查(docs/documents.md)。拿不准就不存:有一条比原文件多出来的问题就拒绝。

#include <string>
#include <vector>

namespace acecode::documents {

struct CheckedDocument {
    std::string bytes;                  // 可以写盘的内容;problems 非空时是空的
    std::vector<std::string> problems;  // 比 baseline 多出来的问题
    std::string error;                  // 包本身读不了
};

// baseline 是磁盘上现有的文件。只看与它不同的部件,大文件不会每次整份查一遍。
CheckedDocument check_for_save(std::string bytes, const std::string& baseline);

} // namespace acecode::documents
