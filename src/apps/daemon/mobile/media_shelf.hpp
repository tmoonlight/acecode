#pragma once
#include <ace_mobile/protocol.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace acecode::daemon {
// Where smaller versions of pictures and videos are kept for the next time.
namespace media_shelf {
std::filesystem::path folder();
// Names a file by what the system says about it, so a changed one is another.
// Empty when it is gone.
std::string identity(const std::string& path);
void touch(const std::filesystem::path& file);
// Makes room, the longest unused first, and clears what an earlier run left.
void tidy();
// Every version there is, those made for earlier connections as well.
std::vector<std::string> paths();
} // namespace media_shelf

// A picture small enough to be there at once: {path} of it, {original: true}
// when the file as it is does as well, or {error}. Takes a moment.
ace::mobile::Json smaller_picture(const std::string& path);
// Which way a photo has to be turned, 1 to 8 as EXIF counts, 1 when it says
// nothing. turned() writes that note into a JPEG that has none.
int photo_orientation(std::string_view jpeg);
std::string turned(std::string jpeg, int orientation);
} // namespace acecode::daemon
