#pragma once
#include "web/handlers/desktop_account.hpp"
#include "web/relay_pass.hpp"
#include <ace_host/database.hpp>
#include <ctime>
#include <memory>
#include <string>

namespace acecode::daemon {
// The ACECode account of a computer without a screen. Its sign-in connects phones
// and nothing else: it opens neither the wallet nor the models of the account.
// Kept in the private database of the pairings.
class TerminalAccount {
public:
    using Request = web::DesktopAccount::Request;
    explicit TerminalAccount(std::string home, Request request = web::DesktopAccount::send);

    // The page on which the owner signs in, in any browser. It shows a code.
    std::string page();
    // False when the code does not belong to the last page or came too late.
    // Throws when the account service cannot be reached.
    bool redeem(const std::string& code);
    // Empty when nobody is signed in.
    std::string name();
    void leave();
    // For the relay, see DesktopAccount::relay_pass. Asked again and again by one thread.
    web::RelayPass pass(const std::string& host, std::time_t now = std::time(nullptr));
private:
    ace::mobile::Database& database();

    const std::string home_;
    const Request request_;
    std::unique_ptr<ace::mobile::Database> database_;
    std::string verifier_;
    std::string token_, host_; // Whom current_ was made for.
    web::RelayPass current_;
    std::time_t expires_ = 0, next_ = 0;
};
} // namespace acecode::daemon
