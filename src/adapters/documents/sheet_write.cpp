#include "sheet_write.hpp"

#include "ooxml/xml_scan.hpp"
#include "ooxml/xml_spans.hpp"

#include <algorithm>

namespace acecode::documents {
namespace {

using namespace acecode::ooxml;

struct CellBody {
    std::string type;      // t 属性,空就不写
    std::string content;
};

std::string wrapped(const std::string& prefix, const char* name, const std::string& text) {
    return "<" + prefix + name + ">" + text + "</" + prefix + name + ">";
}

CellBody value_body(const std::string& prefix, const CellValue& value, bool result) {
    switch (value.kind) {
    case CellValue::Kind::Blank: return {};
    case CellValue::Kind::Number: return {"", wrapped(prefix, "v", exact_number(value.number))};
    case CellValue::Kind::Bool: return {"b", wrapped(prefix, "v", value.number != 0 ? "1" : "0")};
    case CellValue::Kind::Error: return {"e", wrapped(prefix, "v", xml_escape_text(value.text))};
    case CellValue::Kind::Formula: return {"", wrapped(prefix, "f", xml_escape_text(value.text))};
    case CellValue::Kind::Text: break;
    }
    const auto text = xml_escape_text(encode_cell_text(value.text));
    if (result) return {"str", wrapped(prefix, "v", text)};
    // 写成单元格自己的文字,不动共享文字表。
    return {"inlineStr", "<" + prefix + "is><" + prefix + "t xml:space=\"preserve\">" + text + "</" + prefix + "t></" + prefix + "is>"};
}

// 新填的内容;是公式时后面跟着算好的结果。
CellBody new_body(const std::string& prefix, const CellChange& change) {
    auto out = value_body(prefix, *change.value, false);
    if (change.value->kind != CellValue::Kind::Formula || !change.result) return out;
    const auto result = value_body(prefix, *change.result, true);
    return {result.type, out.content + result.content};
}

// 撤销换回来的公式不带结果,补上重新算的。
std::string with_result(const std::string& prefix, const std::string& raw, const std::optional<CellValue>& result) {
    const auto open = raw.find('>');
    const auto close = raw.rfind("</");
    if (!result || result->kind == CellValue::Kind::Blank || open == std::string::npos || close == std::string::npos || close < open) return raw;
    const auto body = value_body(prefix, *result, true);
    const auto type = body.type.empty() ? std::string{} : " t=\"" + body.type + "\"";
    return raw.substr(0, open) + type + raw.substr(open, close - open) + body.content + raw.substr(close);
}

class CellWriter {
public:
    CellWriter(const Sheet& sheet, const CellChanges& changes) : sheet_(sheet), changes_(changes), text_(sheet.text()), prefix_(sheet.prefix()) {}

    std::string write() {
        const auto& doc = sheet_.frame();
        std::string data = rows();
        std::vector<XmlEdit> edits;
        const int dimension = doc.child(doc.root(), "dimension");
        if (dimension >= 0) {
            if (auto range = parse_range(doc.node(dimension).value("ref"))) {
                bool grown = false;
                for (const auto& [at, change] : changes_) {
                    const bool filled = change.raw ? !change.raw->empty() : change.value && change.value->kind != CellValue::Kind::Blank;
                    if (!filled || range->contains(at)) continue;
                    grown = true;
                    range->first.row = std::min(range->first.row, at.row);
                    range->first.column = std::min(range->first.column, at.column);
                    range->last.row = std::max(range->last.row, at.row);
                    range->last.column = std::max(range->last.column, at.column);
                }
                if (grown) {
                    auto edit = set_attribute_edit(doc.node(dimension), "ref", range_name(*range));
                    edits.push_back({sheet_.from_frame(edit.begin), sheet_.from_frame(edit.end), std::move(edit.replacement)});
                }
            }
        }
        edits.push_back({sheet_.data_begin(), sheet_.data_end(), std::move(data)});
        return apply_xml_edits(text_, std::move(edits)).value_or(text_);
    }

private:
    std::string slice(std::size_t begin, std::size_t end) const { return text_.substr(begin, end - begin); }

    // 整个 sheetData:旧行照抄,改过的行重排,新行插在该在的位置。
    std::string rows() {
        std::string out;
        out.reserve(sheet_.data_end() - sheet_.data_begin() + changes_.size() * 48 + 64);
        const auto open = slice(sheet_.data_begin(), sheet_.data_open_end());
        const bool hollow = sheet_.data_open_end() == sheet_.data_end();
        out += hollow ? open.substr(0, open.rfind('/')) + ">" : open;
        auto change = changes_.begin();
        std::size_t copied = sheet_.data_open_end();
        // 有的软件不写行号和地址,靠先后顺序数;插了新的之后就数不对,所以凡是没写的都补上。
        const bool number_all = std::any_of(sheet_.rows().begin(), sheet_.rows().end(), [](const SheetRow& row) { return !row.addressed; }) ||
                                std::any_of(sheet_.cells().begin(), sheet_.cells().end(), [](const SheetCell& cell) { return !cell.addressed; });
        for (const auto& row : sheet_.rows()) {
            while (change != changes_.end() && change->first.row < row.number) new_row(out, copied, row.begin, change);
            const bool touched = change != changes_.end() && change->first.row == row.number;
            if (!touched && !number_all) continue;
            out.append(text_, copied, row.begin - copied);
            changed_row(out, row, change, number_all);
            copied = row.end;
        }
        while (change != changes_.end()) new_row(out, copied, sheet_.data_close_begin(), change);
        if (!hollow) out.append(text_, copied, sheet_.data_close_begin() - copied);
        return out + "</" + prefix_ + "sheetData>";
    }

    void new_row(std::string& out, std::size_t& copied, std::size_t until, CellChanges::const_iterator& change) {
        out.append(text_, copied, until - copied);
        copied = until;
        const int number = change->first.row;
        std::string cells;
        for (; change != changes_.end() && change->first.row == number; ++change) cells += new_cell(change->first, change->second, 0);
        if (!cells.empty()) out += "<" + prefix_ + "row r=\"" + std::to_string(number) + "\">" + cells + "</" + prefix_ + "row>";
    }

    void changed_row(std::string& out, const SheetRow& row, CellChanges::const_iterator& change, bool number_all) {
        const auto open = slice(row.begin, row.open_end);
        out += row_tag(open, row);
        std::size_t copied = row.open_end;
        for (std::size_t i = row.first_cell; i < row.first_cell + row.cell_count; ++i) {
            const auto& cell = sheet_.cells()[i];
            while (change != changes_.end() && change->first < cell.at) {
                out.append(text_, copied, cell.begin - copied);
                copied = cell.begin;
                out += new_cell(change->first, change->second, row.style);
                ++change;
            }
            const bool touched = change != changes_.end() && change->first == cell.at;
            if (!touched && !(number_all && !cell.addressed)) continue;
            out.append(text_, copied, cell.begin - copied);
            out += changed_cell(cell, touched ? change->second : CellChange{});
            if (touched) ++change;
            copied = cell.end;
        }
        out.append(text_, copied, row.close_begin > copied ? row.close_begin - copied : 0);
        for (; change != changes_.end() && change->first.row == row.number; ++change) out += new_cell(change->first, change->second, row.style);
        out += "</" + prefix_ + "row>";
    }

    // 行的开始标签:补上行号,去掉可能对不上的 spans(只是给读取程序的提示)。
    std::string row_tag(const std::string& open, const SheetRow& row) const {
        XmlTag tag;
        XmlScanner(open).next(tag);
        std::string head(tag.head);
        if (const auto at = head.find(" spans="); at != std::string::npos) {
            const auto quote = head.find_first_of("\"'", at);
            const auto close = quote == std::string::npos ? quote : head.find(head[quote], quote + 1);
            if (close != std::string::npos) head.erase(at, close + 1 - at);
        }
        if (!row.addressed) head = " r=\"" + std::to_string(row.number) + "\"" + head;
        while (!head.empty() && head.back() == ' ') head.pop_back();
        return "<" + std::string(tag.name) + head + ">";
    }

    std::string element(CellAt at, int style, const std::string& type, const std::string& metadata, const std::string& content) const {
        std::string out = "<" + prefix_ + "c r=\"" + cell_name(at) + "\"";
        if (style > 0) out += " s=\"" + std::to_string(style) + "\"";
        if (!type.empty()) out += " t=\"" + type + "\"";
        out += metadata;
        return content.empty() ? out + "/>" : out + ">" + content + "</" + prefix_ + "c>";
    }

    std::string new_cell(CellAt at, const CellChange& change, int row_style) const {
        if (change.raw) return with_result(prefix_, *change.raw, change.result);
        const auto body = change.value ? new_body(prefix_, change) : CellBody{};
        const int style = change.style.value_or(row_style ? row_style : sheet_.column_style(at.column));
        if (body.content.empty() && !change.style) return {};
        return element(at, style, body.type, {}, body.content);
    }

    std::string changed_cell(const SheetCell& cell, const CellChange& change) const {
        if (change.raw) return with_result(prefix_, *change.raw, change.result);
        const int style = change.style.value_or(cell.style);
        if (change.value) {
            const auto body = new_body(prefix_, change);
            return element(cell.at, style, body.type, {}, body.content);
        }
        XmlTag tag;
        XmlScanner(text_, cell.begin).next(tag);
        std::string metadata;
        // cm 说明这是动态数组公式,公式还在就要留着;vm 属于旧结果。
        for (const auto* name : {"cm", "vm", "ph"}) {
            if (tag.has(name) && !(change.result && std::string_view(name) == "vm")) {
                metadata += " " + std::string(name) + "=\"" + std::string(tag.raw(name)) + "\"";
            }
        }
        if (!change.formula && !change.result) {
            const auto content = slice(cell.open_end, cell.end);
            const auto type = std::string(tag.raw("t"));
            const auto open = element(cell.at, style, type, metadata, {});
            return content.empty() ? open : open.substr(0, open.size() - 2) + ">" + content;
        }
        const auto formula = change.formula.value_or(slice(cell.formula_begin, cell.formula_end));
        if (!change.result) return element(cell.at, style, std::string(tag.raw("t")), metadata, formula + slice(cell.value_begin, cell.value_end));
        const auto body = value_body(prefix_, *change.result, true);
        return element(cell.at, style, body.type, metadata, formula + body.content);
    }

    const Sheet& sheet_;
    const CellChanges& changes_;
    const std::string& text_;
    const std::string& prefix_;
};

} // namespace

std::string write_cells(const Sheet& sheet, const CellChanges& changes) { return CellWriter(sheet, changes).write(); }

} // namespace acecode::documents
