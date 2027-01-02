#pragma once
#include <string>

namespace acecode::daemon {
// Which computer this is for the person who uses it, whatever data directory
// ACECode runs with: a phone that meets it under a new number replaces the old
// entry instead of listing it twice. Nobody can tell the computer from it. Empty
// in a container, where many share what it is made of.
std::string machine_id();
// "Windows", "macOS" or "Linux", to tell two of one name apart.
std::string system_name();
// A folder every ACECode of this person on this computer agrees on, whatever
// HOME says. Empty when there is none. Made when it is missing.
std::string machine_folder();
} // namespace acecode::daemon
