#pragma once

// 文件参数怎样变成磁盘上的路径。PPT、Word、Excel 的工具共用。

#include "tool_executor.hpp"

#include <cstdint>
#include <string>

namespace acecode {

struct ResolvedDocumentPath {
    std::string path;
    std::string error;
};

// 相对路径按会话目录算:daemon 进程自己的当前目录与会话无关。
ResolvedDocumentPath resolve_document_path(const std::string& given, const ToolContext& ctx);
// 同上,并要求是一个已有的普通文件。正被整份替换时会稍等再看。
ResolvedDocumentPath resolve_document_file(const std::string& given, const ToolContext& ctx);

// 文件是否超过 limit 字节。这一刻看不到大小的算没超过,由读的一步去报错。
bool document_larger_than(const std::string& path, std::uintmax_t limit);

// 改文件之前登记检查点,失败只记日志。
void save_document_checkpoint(const ToolContext& ctx, const std::string& path);

} // namespace acecode
