#pragma once

#include <functional>
#include <string>
#include <system_error>

namespace acecode::ooxml {

enum class DocumentFileMode { Replace, Create };

// Stage a complete document on the destination filesystem. Create fails with
// file_exists if another writer acquired the name first. A replacement can be
// cancelled after staging, immediately before each install attempt.
std::error_code write_document_file(const std::string& path, const std::string& bytes, DocumentFileMode mode,
                                    const std::function<bool()>& can_replace = {});

} // namespace acecode::ooxml
