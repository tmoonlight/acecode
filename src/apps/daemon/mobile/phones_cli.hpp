#pragma once
#include <chrono>
#include <functional>
#include <iosfwd>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace acecode::daemon {
class TerminalAccount;

// The pairing panel of the desktop for computers without one: the same grants,
// codes and switch, in a terminal.
struct PhoneTerminal {
    std::ostream& out;
    std::string home; // The data directory.
    bool english = false;
    std::function<bool(std::chrono::milliseconds)> pause; // False once the user wants to stop.
    std::function<std::pair<int, int>()> size = {}; // Columns and rows, 0 when unknown.
};
// Shows codes until a phone scanned one. Needs a daemon that answers phones.
int show_invitation(const PhoneTerminal& terminal);
// [on | off | add [folder] | remove <number> | logout], nothing lists the paired phones.
int manage_phones(const PhoneTerminal& terminal, const std::vector<std::string>& arguments, const std::string& folder,
                  TerminalAccount& account);
// Names the page to sign in on and takes the code it shows. ask reads a line, nothing
// at the end of the input. An exit code, 0 once signed in.
int sign_in(const PhoneTerminal& terminal, TerminalAccount& account, const std::function<std::optional<std::string>()>& ask);

// acecode daemon pair: folder becomes a project on the phone. start runs a
// daemon when none answers phones, and returns an exit code.
int run_pair(const std::string& folder, const std::function<int()>& start);
// acecode daemon phones ...
int run_phones(const std::vector<std::string>& arguments, const std::string& folder);
} // namespace acecode::daemon
