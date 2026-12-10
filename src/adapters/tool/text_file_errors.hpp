#pragma once

#include <string>

#include "utils/text_file_buffer.hpp"

namespace acecode {

// Add model-facing recovery instructions to codec errors. The error kind and
// all file data remain unchanged; decode metadata mirrors the displayed error.
TextBufferResult with_text_file_tool_errors(TextBufferResult result);
TextEncodeResult with_text_file_tool_errors(TextEncodeResult result);

// 这个文件有专门的读取工具时,在「不是文本文件」的错误后面告诉模型用哪个。
std::string with_reader_hint(const std::string& error, const std::string& path);

} // namespace acecode
