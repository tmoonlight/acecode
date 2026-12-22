#pragma once

// 对话里读写 Word / Excel 的四个工具:docx_read / docx_edit / xlsx_read / xlsx_edit(docs/documents.md)。

#include "tool_executor.hpp"

#include <string>

namespace acecode {

ToolImpl create_docx_read_tool();
ToolImpl create_docx_edit_tool();
ToolImpl create_xlsx_read_tool();
ToolImpl create_xlsx_edit_tool();

// 读这种文件该用的工具名(原生名);不是 Office 文件时返回空串。
std::string office_reader_name(const std::string& path);

} // namespace acecode
