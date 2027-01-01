#include "terminal_account.hpp"
#include "utils/token.hpp"
#include <ace_mobile/protocol.hpp>
#include <stdexcept>

namespace acecode::daemon {
using namespace ace::mobile;
namespace {
constexpr char redirect[] = "urn:acecode:terminal";
constexpr char record[] = "login";
} // namespace

TerminalAccount::TerminalAccount(std::string home, Request request)
    : home_(std::move(home)), request_(std::move(request)) {}

Database& TerminalAccount::database() {
    if (!database_) database_ = std::make_unique<Database>(home_,Database::Scope::LocalNetwork);
    return *database_;
}

std::string TerminalAccount::page() {
    verifier_ = generate_auth_token();
    return "https://customers.acecode.cc/customerv2/desktop?client_id=acecode-terminal"
           "&code_challenge_method=S256&code_challenge=" + web::DesktopAccount::challenge(verifier_) +
           "&redirect_uri=" + redirect;
}

bool TerminalAccount::redeem(const std::string& code) {
    const auto reply = request_("token",{{"grant_type","authorization_code"},{"code",code},
                                         {"code_verifier",verifier_},{"redirect_uri",redirect}},{});
    if (reply.status == 400 || reply.status == 401) return false;
    const auto token = reply.data.is_object() ? text(reply.data,"relay_token") : std::string();
    if (reply.status != 200 || token.rfind("acm_",0) != 0 || token.size() != 47)
        throw std::runtime_error("the account service did not answer");
    const auto account = reply.data.value("account",Json::object());
    database().put(record,{{"token",token},{"name",text(account,"username")}});
    return true;
}

std::string TerminalAccount::name() { return text(database().get(record),"name"); }

void TerminalAccount::leave() {
    const auto token = text(database().get(record),"token");
    database().erase(record);
    if (!token.empty()) request_("revoke",{{"refresh_token",token}},{});
}

web::RelayPass TerminalAccount::pass(const std::string& host, std::time_t now) {
    const auto token = text(database().get(record),"token");
    if (token != token_ || host != host_) {
        token_ = token;
        host_ = host;
        current_ = {};
        expires_ = next_ = 0;
    }
    if (token.empty()) return {};
    current_.signed_in = true;
    if (now >= expires_) current_.value.clear();
    if (now < next_) return current_;
    next_ = now + 60; // In case nobody answers.
    const auto reply = request_("relay",{{"host",host}},token);
    if (reply.status == 401) {
        // Signed out elsewhere. A sign-in that came meanwhile stays.
        if (text(database().get(record),"token") == token) database().erase(record);
        token_.clear();
        return {};
    }
    web::read_relay_pass(reply.status,reply.data,now,current_,expires_,next_);
    return current_;
}
} // namespace acecode::daemon
