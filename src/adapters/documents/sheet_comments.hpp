#pragma once

// Excel 批注的读和写(docs/documents.md)。
//
// Excel 有两套:新式批注(threadedComments 加人员表,能回复和解决)和旧式备注(comments 加 VML 绘图)。
// 新式的每一串还要在旧式的部件里留一份备份,不认识新式的程序才看得到。新建一律写新式;旧式备注只能改和删。

#include "comments.hpp"
#include "workbook.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace acecode::documents {

// index 是 -1 时给出所有工作表的,按工作表和行列排。编号和位置都是「工作表!格子」。
std::vector<DocumentComment> sheet_comments(const Package& package, const Workbook& workbook, int index = -1);

// 给模型看的:这张表(给了 range 就只有这一片)的批注,以及别的哪些表也有。
std::string describe_sheet_comments(const Package& package, const Workbook& workbook, int index, const std::optional<CellRange>& range,
                                    std::size_t max_bytes);

// 一格上的批注在各部件里的原文,撤销时比对和放回用。
struct CellNotes {
    std::string threads;   // 新式批注和回复
    std::string backup;    // 旧式部件里的那一条
    std::string shape;     // 备注框
    std::size_t author = 0;    // backup 里写的作者序号和它指的名字
    std::string author_name;
    bool same(const CellNotes& other) const { return threads == other.threads && backup == other.backup && shape == other.shape; }
    bool empty() const { return threads.empty() && backup.empty() && shape.empty(); }
};
using SheetNotes = std::map<CellAt, CellNotes>;
SheetNotes sheet_notes(const Package& package, const Workbook& workbook, int index);

// 改批注。做不了时抛 EditError。工作表部件由调用方写完之后再调 finish()。
class SheetCommentEditor {
public:
    SheetCommentEditor(Package& package, const Workbook& workbook, std::string author)
        : package_(package), workbook_(workbook), author_(std::move(author)) {}

    void add(int index, CellAt at, const std::string& text);
    void reply(int index, CellAt at, const std::string& text);
    void resolve(int index, CellAt at, bool resolved);
    void remove(int index, CellAt at);
    void set_note(int index, CellAt at, const std::string& text);
    // 撤销:那次修改把 before 变成了 after,这里把不同的几格换回 before。现在的样子与 after 对不上就抛 EditError。
    void restore(int index, const SheetNotes& before, const SheetNotes& after);
    void finish();

private:
    enum class Found { None, Thread, Note };
    Found kind_at(int index, CellAt at) const;
    CellAt anchor(int index, CellAt at) const;       // 合并的格子里,批注挂在左上角那格
    const WorkbookSheet& info(int index) const { return workbook_.sheets()[static_cast<std::size_t>(index)]; }
    std::string name(int index, CellAt at) const { return info(index).name + "!" + cell_name(at); }
    void require_thread(int index, CellAt at) const;
    std::string person();
    void write_backup(int index, CellAt at);         // 按新式批注现在的内容重写旧式备份
    std::string known_drawing(int index) const;      // 旧式备注的绘图部件,没有是空串
    std::string drawing(int index);                  // 没有就新建
    void add_shape(int index, CellAt at);

    Package& package_;
    const Workbook& workbook_;
    std::string author_;
    struct DrawingLink {
        std::string id;
        std::string part;
    };
    std::map<int, DrawingLink> links_;               // 新建了绘图、还要写进工作表的
};

} // namespace acecode::documents
