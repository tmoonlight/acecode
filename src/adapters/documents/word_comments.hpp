#pragma once

// Word 批注的读和写(docs/documents.md)。
//
// 一串批注散在几个部件里:正文里的范围标记和引用、comments.xml 的内容、commentsExtended.xml 的回复关系和
// 解决状态、people.xml 的人员。缺哪个就补哪个,删批注时几处一起删。

#include "comments.hpp"
#include "word_model.hpp"

#include <set>
#include <string>
#include <utility>
#include <vector>

namespace acecode::documents {

// 正文里引用到的批注,按在文件里的先后;回复归到它所属的那一串。
std::vector<DocumentComment> word_comments(const Package& package, const WordDocument& document);

// 改批注。内容部件当场改好;正文归调用方管,最后经 finish() 补上回复的标记、去掉删掉的标记。
// 做不了时抛 EditError。
class WordCommentEditor {
public:
    WordCommentEditor(Package& package, const WordDocument& document, std::string author);

    // 新批注的编号,以及要放在被批文字两头的标记。
    struct Added {
        std::string id;
        std::string start;
        std::string end;
    };
    Added add(const std::string& text);
    void reply(const std::string& id, const std::string& text);
    void resolve(const std::string& id, bool resolved);
    void remove(const std::string& id);

    // body 是改完的正文。原来有、现在没有引用的批注(所在的段落被删了)也一起清掉。
    std::string finish(std::string body);

private:
    struct Entry {
        std::string id;
        std::string para;    // 批注最后一段的编号,别的部件靠它找到这条批注
        std::string parent;
    };
    std::vector<Entry> entries() const;
    std::vector<Entry> thread(const std::string& id) const; // 第一条是批注本身
    std::string append(const std::string& text, const std::string& parent);
    void ensure_para(const std::string& id);
    void set_extended(const std::string& para, const std::string& name, const std::string& value);
    void erase(const std::set<std::string>& ids);
    std::string reference(const std::string& id) const;
    std::string fresh_para() const;

    Package& package_;
    const WordDocument& document_;
    std::string author_;
    std::string comments_part_;
    std::string extended_part_;
    std::string reference_style_;
    std::string text_style_;
    std::vector<std::pair<std::string, std::string>> replies_; // 所属批注 → 回复
    std::set<std::string> removed_;
};

// 撤销:那次修改把 before 里的批注变成了 after 里的,这里把不同的几条换回 before(正文里的标记不归这里管)。
// 现在的样子与 after 对不上就抛 EditError。返回这里管的部件名。
std::vector<std::string> restore_word_comments(Package& package, const std::string& main, const Package& before, const Package& after);

} // namespace acecode::documents
