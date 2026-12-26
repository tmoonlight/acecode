#include "markdown_plain_text.hpp"

#include "llm/inline_visual_blocks.hpp"
#include "markdown_lexer.hpp"
#include "utils/encoding.hpp"

#include <string_view>
#include <vector>

namespace acecode::markdown {
namespace {

// 通知最多显示 80 字,超长回复没有必要整篇解析。
constexpr std::size_t kMaxSourceBytes = 20000;

// 追加一段文字:内部空白折成一个空格,段与段之间补一个空格。
void append_segment(std::string& out, std::string_view text) {
    bool pending_space = !out.empty();
    for (const char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            pending_space = !out.empty();
            continue;
        }
        if (pending_space) out.push_back(' ');
        pending_space = false;
        out.push_back(c);
    }
}

std::string inline_text(const std::vector<Token>& tokens) {
    std::string out;
    for (const auto& token : tokens) {
        if (token.type == TokenType::Br) out.push_back(' ');
        else if (!token.children.empty()) out += inline_text(token.children);
        else out += token.text; // Html 也按原文保留:vector<int> 会被认成标签
    }
    return out;
}

// 任务清单的方框 `[ ] ` / `[x] `。
std::string without_task_box(std::string text) {
    if (text.size() > 4 && text[0] == '[' && text[2] == ']' && text[3] == ' ' &&
        (text[1] == ' ' || text[1] == 'x' || text[1] == 'X')) {
        text.erase(0, 4);
    }
    return text;
}

void collect(const std::vector<Token>& tokens, std::string& prose, std::string& fallback) {
    for (const auto& token : tokens) {
        switch (token.type) {
            case TokenType::Heading:
            case TokenType::Paragraph:
                append_segment(prose, inline_text(token.children));
                break;
            case TokenType::Text: // 列表项的正文
                append_segment(prose, without_task_box(inline_text(token.children)));
                break;
            case TokenType::Blockquote:
            case TokenType::List:
            case TokenType::ListItem:
                collect(token.children, prose, fallback);
                break;
            case TokenType::Code:
                append_segment(fallback, token.lang == "visual" || token.lang == "mermaid"
                    ? std::string_view(kInlineVisualPlaceholder)
                    : std::string_view(token.text));
                break;
            case TokenType::Table:
                for (const auto& cell : token.header_cells) append_segment(fallback, inline_text(cell));
                for (const auto& row : token.body_rows) {
                    for (const auto& cell : row) append_segment(fallback, inline_text(cell));
                }
                break;
            default:
                break;
        }
    }
}

} // namespace

std::string markdown_to_plain_text(const std::string& markdown) {
    std::string prose;
    std::string fallback;
    collect(lex(truncate_utf8_prefix(markdown, kMaxSourceBytes)), prose, fallback);
    return prose.empty() ? fallback : prose;
}

} // namespace acecode::markdown
