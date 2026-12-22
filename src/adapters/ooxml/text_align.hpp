#pragma once

// 新旧文字怎样对应。PPT 和 Word 改文字都用它:没变的段落原样留着,改过的段落只换不同的那几个字。

#include <cstddef>
#include <string>
#include <vector>

namespace acecode::ooxml {

// 每一行新文字对应哪一行旧文字(从 0 数),-1 表示新加的。相同的行先对上,两个对上的行之间剩下的按先后配对。
std::vector<int> pair_lines(const std::vector<std::string>& before, const std::vector<std::string>& after);

// 把 before 的 [begin, end) 换成 insert。
struct TextChange {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string insert;
};
// 从 before 变成 after 要换的各处,从前往后排。没变的文字不在里面,它们各自的格式才留得住。
// 不会切开一个 UTF-8 字符、一个英文单词,或「[[equation]]」这样的记号。
std::vector<TextChange> text_changes(const std::string& before, const std::string& after);

} // namespace acecode::ooxml
