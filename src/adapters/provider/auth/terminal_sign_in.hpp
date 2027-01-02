#pragma once

#include <functional>
#include <iosfwd>
#include <optional>
#include <string>

namespace acecode {
class DesktopAccount;

// The login of the desktop, for a terminal. The browser may run on any device:
// its page shows a code that is typed in here.
struct SignInTerminal {
    std::ostream& out;
    bool english = false;
    // Reads a line, nothing at the end of the input.
    std::function<std::optional<std::string>()> ask;
    // Opens an address on this computer, where somebody could see it.
    std::function<void(const std::string& url)> open = {};
};

// The terminal this process runs in. locale is the preference of the user.
SignInTerminal standard_terminal(const std::string& locale);

// Signs in unless this computer already is, and says as whom. False when the
// user gave up. Without a network it goes on asking.
bool sign_in(DesktopAccount& account, const SignInTerminal& terminal);

// Signs out. False when the login could not be ended.
bool sign_out(DesktopAccount& account, const SignInTerminal& terminal);

// Has the daemons of this data directory look at the login again, so that
// phones and models come and go at once.
void announce_login();
} // namespace acecode
