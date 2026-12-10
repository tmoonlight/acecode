#include "slides_file.hpp"

#include "utils/atomic_file.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <system_error>

namespace acecode::slides {

bool replace_slides_file(const std::string& path, const std::string& bytes) {
    if (atomic_write_file(path, bytes, false, true)) return true;
    std::error_code ignored;
    std::filesystem::remove(path_from_utf8(path + ".tmp"), ignored);
    return false;
}

} // namespace acecode::slides
