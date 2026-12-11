#pragma once

#include <string>
#include <system_error>

namespace acecode::slides {

enum class SlidesFileMode { Replace, Create };

// Stage a complete document on the destination filesystem. Create fails with
// file_exists if another writer acquired the name first.
std::error_code write_slides_file(const std::string& path, const std::string& bytes, SlidesFileMode mode);

} // namespace acecode::slides
