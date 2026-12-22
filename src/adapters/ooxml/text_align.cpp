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

TextChange text_change(const std::string& before, const std::string& after) {
    std::size_t head = 0;
    const auto shorter = std::min(before.size(), after.size());
    while (head < shorter && before[head] == after[head]) ++head;
    while (head > 0 && ((head < before.size() && is_continuation(before[head])) ||
                        (head < after.size() && is_continuation(after[head])))) --head;
    std::size_t tail = 0;
    while (tail < shorter - head && before[before.size() - 1 - tail] == after[after.size() - 1 - tail]) ++tail;
    while (tail > 0 && is_continuation(before[before.size() - tail])) --tail;
    return {head, before.size() - tail, after.substr(head, after.size() - tail - head)};
}

} // namespace acecode::ooxml
