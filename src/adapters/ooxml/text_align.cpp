#include "text_align.hpp"

#include <algorithm>
#include <cstdint>

namespace acecode::ooxml {
namespace {

constexpr std::size_t kMaxAlignedLines = 2000;

bool is_continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// 最长公共子序列:返回每一行新文字对应的旧行,没有就是 -1。
std::vector<int> align(const std::vector<std::string>& before, const std::vector<std::string>& after) {
    std::vector<int> match(after.size(), -1);
    const auto rows = before.size();
    const auto columns = after.size();
    if (rows > kMaxAlignedLines || columns > kMaxAlignedLines) return match;
    std::vector<std::vector<std::uint16_t>> best(rows + 1, std::vector<std::uint16_t>(columns + 1, 0));
    for (std::size_t i = rows; i-- > 0;) {
        for (std::size_t j = columns; j-- > 0;) {
            best[i][j] = before[i] == after[j] ? static_cast<std::uint16_t>(best[i + 1][j + 1] + 1)
                                               : std::max(best[i + 1][j], best[i][j + 1]);
        }
    }
    for (std::size_t i = 0, j = 0; i < rows && j < columns;) {
        if (before[i] == after[j]) match[j++] = static_cast<int>(i++);
        else if (best[i + 1][j] >= best[i][j + 1]) ++i;
        else ++j;
    }
    return match;
}

// 一个英文单词、一个记号([[equation]])或一个别的字符。
std::vector<std::string> split_words(const std::string& text) {
    const auto is_word = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    std::vector<std::string> out;
    for (std::size_t at = 0; at < text.size();) {
        auto end = at + 1;
        if (is_word(text[at])) {
            while (end < text.size() && is_word(text[end])) ++end;
        } else if (const auto close = text.compare(at, 2, "[[") == 0 ? text.find("]]", at) : std::string::npos; close != std::string::npos) {
            end = close + 2;
        } else {
            while (end < text.size() && is_continuation(text[end])) ++end;
        }
        out.push_back(text.substr(at, end - at));
        at = end;
    }
    return out;
}

// 控制字符(换行)不算:它们在文件里是单独的元素。
bool single_character(const std::string& text) {
    return !text.empty() && static_cast<unsigned char>(text[0]) >= 0x20 && std::all_of(text.begin() + 1, text.end(), is_continuation);
}

} // namespace

std::vector<int> pair_lines(const std::vector<std::string>& before, const std::vector<std::string>& after) {
    auto match = align(before, after);
    std::size_t next_old = 0;
    for (std::size_t j = 0; j < after.size(); ++j) {
        if (match[j] >= 0) {
            next_old = static_cast<std::size_t>(match[j]) + 1;
            continue;
        }
        std::size_t limit = before.size();
        for (std::size_t k = j + 1; k < after.size(); ++k) {
            if (match[k] < 0) continue;
            limit = static_cast<std::size_t>(match[k]);
            break;
        }
        if (next_old < limit) match[j] = static_cast<int>(next_old++);
    }
    return match;
}

std::vector<TextChange> text_changes(const std::string& before, const std::string& after) {
    const auto old_words = split_words(before);
    const auto new_words = split_words(after);
    std::size_t head = 0;
    const auto shorter = std::min(old_words.size(), new_words.size());
    while (head < shorter && old_words[head] == new_words[head]) ++head;
    std::size_t tail = 0;
    while (tail < shorter - head && old_words[old_words.size() - 1 - tail] == new_words[new_words.size() - 1 - tail]) ++tail;
    const std::vector<std::string> old_middle(old_words.begin() + head, old_words.end() - tail);
    const std::vector<std::string> new_middle(new_words.begin() + head, new_words.end() - tail);
    const auto match = align(old_middle, new_middle);

    std::vector<TextChange> out;
    std::size_t at = 0; // before 里的字节位置
    for (std::size_t i = 0; i < head; ++i) at += old_words[i].size();
    std::size_t old_index = 0;
    std::size_t kept_since = 0; // 上一处改动之后留着没动的词,从 old_middle 的哪里开始
    for (std::size_t j = 0; j <= new_middle.size(); ++j) {
        const auto stop = j == new_middle.size() ? old_middle.size() : match[j] < 0 ? old_index : static_cast<std::size_t>(match[j]);
        const bool added = j < new_middle.size() && match[j] < 0;
        if (stop > old_index || added) {
            if (out.empty() || out.back().end != at) {
                const auto kept = out.empty() ? std::string{} : before.substr(out.back().end, at - out.back().end);
                // 两处改动之间只隔着一个字时并成一处:整句重写时零星撞上的「的」不该带着旧格式留下。
                if (!out.empty() && old_index - kept_since == 1 && single_character(kept)) {
                    out.back().insert += kept;
                    out.back().end = at;
                } else {
                    out.push_back({at, at, {}});
                }
            }
            for (; old_index < stop; ++old_index) at += old_middle[old_index].size();
            out.back().end = at;
            if (added) out.back().insert += new_middle[j];
            kept_since = old_index;
        }
        if (j < new_middle.size() && match[j] >= 0) at += old_middle[old_index++].size();
    }
    return out;
}

} // namespace acecode::ooxml
