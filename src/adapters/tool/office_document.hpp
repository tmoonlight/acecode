#pragma once

// 读、改、存一份 Office 文件(.pptx / .docx / .xlsx)的唯一入口。网页里的保存和对话里的工具都走这里,
// 所以锁、版本比对、检查点和整份替换只有一套;各格式只提供自己的「存盘前修补和检查」。

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace acecode {

constexpr std::uint64_t kMaxOfficeBytes = 200ull * 1024 * 1024;
constexpr std::size_t kDocumentRevisionLength = 12;

inline std::string document_revision_line(const std::string& revision) {
    return "revision: " + revision.substr(0, kDocumentRevisionLength) + "\n";
}

struct DocumentUpdate {
    enum class Status {
        Saved,      // 写好了,或内容没有变化
        IoError,    // 读不了
        Conflict,   // 磁盘上的内容不是 expected_revision
        Declined,   // change 自己放弃了,detail 是它给的原因
        Rejected,   // 改完的文件 Office 打不开,detail 是原因
        Busy,       // 换不上去,多半是 Office 正开着
    };
    Status status = Status::IoError;
    std::string revision;  // Saved:写好之后的版本;Conflict:磁盘上现在的版本
    std::string detail;
    bool written = false;
};

struct PreparedDocument {
    std::string bytes;                  // 可以写盘的内容;空表示不能写
    std::vector<std::string> problems;  // 不能写的原因
    std::string error;
};

struct DocumentUpdateRequest {
    std::string path;
    std::string expected_revision;  // 空表示不比对;可以只给开头至少 12 位(对话工具用的短写法)
    // 从现有内容得到新内容;返回 nullopt 表示放弃,error 写原因。在文件锁里调用。
    std::function<std::optional<std::string>(const std::string& current, std::string& error)> change;
    // 存盘前的修补和检查,必须给。
    std::function<PreparedDocument(std::string next, const std::string& current)> prepare;
    std::function<void()> before_write;  // 换文件之前,用来存检查点
    bool recheck_before_replace = false; // 防止外部程序在生成新文稿或等待替换期间改了原文件
};

DocumentUpdate update_document_file(const DocumentUpdateRequest& request);

// 新建一份,内容是 bytes。已经有同名文件返回 Conflict,不覆盖。
DocumentUpdate create_document_file(const std::string& path, const std::string& bytes, const std::function<void()>& before_write = {});

// 在文件锁里读整份内容。正被别的程序整份替换时会稍等再试。
std::optional<std::string> read_document_file(const std::string& path);

// 小写的扩展名,带点。
std::string lowercase_extension(const std::string& path);

} // namespace acecode
