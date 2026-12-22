#include "office_edits.hpp"

#include "ooxml/edit_params.hpp"
#include "ooxml/xml_spans.hpp"
#include "sheet_edit.hpp"
#include "word_comments.hpp"
#include "word_model.hpp"

#include <algorithm>
#include <string_view>

// 撤销一次修改(docs/documents.md)。Excel 的单元格和批注在 sheet_edit.cpp 里换回,这里管 Word 正文和其余部件。

namespace acecode::documents {
namespace {

using ooxml::edit::EditError;
using ooxml::edit::fail;

using Pieces = std::vector<std::string_view>;

// 正文拆成一段一段;段落之间的东西(表格的框架、分节)自成一块。连起来就是原文。
Pieces pieces_of(const WordDocument& document) {
    const std::string_view text = document.doc->text();
    Pieces out;
    std::size_t at = 0;
    for (const auto& paragraph : document.paragraphs) {
        const auto& node = document.doc->node(paragraph.node);
        if (node.begin > at) out.push_back(text.substr(at, node.begin - at));
        out.push_back(text.substr(node.begin, node.end - node.begin));
        at = node.end;
    }
    out.push_back(text.substr(at));
    return out;
}

// 一处不同:base 的 [begin, end) 在另一份里是 [other_begin, other_end)。
struct Difference {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::size_t other_begin = 0;
    std::size_t other_end = 0;
};

// Myers 的最短改动。改动太多时把中间整块当成一处,结果只会更保守。
std::vector<Difference> differences(const Pieces& base, const Pieces& other) {
    constexpr int kMaxSteps = 1000;
    std::size_t head = 0;
    while (head < base.size() && head < other.size() && base[head] == other[head]) ++head;
    std::size_t tail = 0;
    while (tail < base.size() - head && tail < other.size() - head && base[base.size() - 1 - tail] == other[other.size() - 1 - tail]) ++tail;
    const int n = static_cast<int>(base.size() - head - tail);
    const int m = static_cast<int>(other.size() - head - tail);
    if (!n && !m) return {};
    const std::vector<Difference> whole{{head, head + static_cast<std::size_t>(n), head, head + static_cast<std::size_t>(m)}};
    const auto same = [&](int x, int y) { return base[head + static_cast<std::size_t>(x)] == other[head + static_cast<std::size_t>(y)]; };
    std::vector<std::vector<int>> trace; // 第 d 步时各条对角线走到的 x,下标是 k + d
    int steps = -1;
    for (int d = 0; d <= std::min(n + m, kMaxSteps) && steps < 0; ++d) {
        std::vector<int> reach(static_cast<std::size_t>(2 * d + 1), 0);
        const auto before = [&trace, d](int k) { return trace[static_cast<std::size_t>(d - 1)][static_cast<std::size_t>(k + d - 1)]; };
        for (int k = -d; k <= d; k += 2) {
            int x = 0;
            if (d) x = k == -d || (k != d && before(k - 1) < before(k + 1)) ? before(k + 1) : before(k - 1) + 1;
            int y = x - k;
            while (x < n && y < m && same(x, y)) ++x, ++y;
            reach[static_cast<std::size_t>(k + d)] = x;
            if (x >= n && y >= m) steps = d;
        }
        trace.push_back(std::move(reach));
    }
    if (steps < 0) return whole;
    std::vector<Difference> out;
    int x = n;
    int y = m;
    for (int d = steps; d > 0; --d) {
        const auto& reach = trace[static_cast<std::size_t>(d - 1)];
        const auto before = [&reach, d](int k) { return reach[static_cast<std::size_t>(k + d - 1)]; };
        const int k = x - y;
        const bool inserted = k == -d || (k != d && before(k - 1) < before(k + 1));
        const int from_k = inserted ? k + 1 : k - 1;
        const int from_x = before(from_k);
        const int from_y = from_x - from_k;
        const int to_x = inserted ? from_x : from_x + 1; // 这一步之后、沿对角线往下走之前
        const int to_y = inserted ? from_y + 1 : from_y;
        const Difference step{head + static_cast<std::size_t>(from_x), head + static_cast<std::size_t>(to_x),
                              head + static_cast<std::size_t>(from_y), head + static_cast<std::size_t>(to_y)};
        if (!out.empty() && out.back().begin == step.end && out.back().other_begin == step.other_end) {
            out.back().begin = step.begin;
            out.back().other_begin = step.other_begin;
        } else {
            out.push_back(step);
        }
        x = from_x;
        y = from_y;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

// 两处是不是动了同一个地方。紧挨着的两段各改各的不算;都往同一个位置插东西,先后说不清,算。
bool clash(const Difference& a, const Difference& b) {
    if (a.begin == a.end && b.begin == b.end) return a.begin == b.begin;
    if (a.begin == a.end) return b.begin < a.begin && a.begin < b.end;
    if (b.begin == b.end) return a.begin < b.begin && b.begin < a.end;
    return std::max(a.begin, b.begin) < std::min(a.end, b.end);
}

std::string restored_text(const Pieces& before, const Pieces& after, const Pieces& current) {
    const auto mine = differences(after, before);
    const auto theirs = differences(after, current);
    Pieces out;
    std::size_t copied = 0;
    for (const auto& change : mine) {
        std::size_t place = change.begin;
        for (const auto& other : theirs) {
            if (clash(change, other)) fail(kChangedAgain);
            if (other.end <= change.begin) place = place + (other.other_end - other.other_begin) - (other.end - other.begin);
        }
        out.insert(out.end(), current.begin() + static_cast<std::ptrdiff_t>(copied), current.begin() + static_cast<std::ptrdiff_t>(place));
        out.insert(out.end(), before.begin() + static_cast<std::ptrdiff_t>(change.other_begin), before.begin() + static_cast<std::ptrdiff_t>(change.other_end));
        copied = place + (change.end - change.begin);
    }
    out.insert(out.end(), current.begin() + static_cast<std::ptrdiff_t>(copied), current.end());
    std::string text;
    for (const auto piece : out) text += piece;
    return text;
}

std::vector<std::string> restore_word(Package& package, const Package& before, const Package& after) {
    std::string error;
    const auto was = load_word(before, &error);
    const auto now = was ? load_word(after, &error) : std::nullopt;
    const auto document = now ? load_word(package, &error) : std::nullopt;
    if (!document) fail(error);
    auto wanted = pieces_of(*was);
    const auto expected = pieces_of(*now);
    wanted.front() = expected.front(); // 文档开头声明的命名空间只会越加越多,后来加的内容可能用得到
    auto text = restored_text(wanted, expected, pieces_of(*document));
    auto parts = restore_word_comments(package, document->part, before, after);
    parts.push_back(document->part);
    package.write(document->part, std::move(text));
    return parts;
}

bool ends_with(const std::string& text, std::string_view tail) {
    return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0;
}

// 其余部件(表格的列名……)只能整个换回。登记表、人员表、备注框只会越加越多,留着现在的。
void restore_others(Package& package, const Package& before, const Package& after, const std::vector<std::string>& done) {
    for (const auto& part : before.parts()) {
        if (std::find(done.begin(), done.end(), part) != done.end()) continue;
        if (part == "[Content_Types].xml" || ends_with(part, ".rels") || ends_with(part, ".vml") || ends_with(part, "/people.xml") || ends_with(part, "/calcChain.xml")) continue;
        const auto wanted = before.read(part);
        const auto expected = after.read(part);
        if (wanted == expected) continue;
        const auto current = package.read(part);
        if (current == wanted) continue;
        if (current != expected || !wanted || !expected) fail(kChangedAgain);
        package.write(part, *wanted);
    }
}

} // namespace

std::optional<std::string> revert_document_edits(DocumentKind kind, const std::string& before, const std::string& after,
                                                 const std::string& current, std::string& error) {
    if (current == after) return before;
    const auto was = Package::open(before, &error);
    const auto now = was ? Package::open(after, &error) : nullptr;
    const auto package = now ? Package::open(current, &error) : nullptr;
    if (!package) return std::nullopt;
    try {
        const auto done = kind == DocumentKind::Word ? restore_word(*package, *was, *now) : restore_sheet_edits(*package, *was, *now);
        restore_others(*package, *was, *now, done);
    } catch (const EditError& problem) {
        error = problem.message;
        return std::nullopt;
    }
    return package->save(&error);
}

} // namespace acecode::documents
