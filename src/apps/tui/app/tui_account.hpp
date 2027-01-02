#pragma once
#include "tui/app/ui_post_target.hpp"
#include "utils/lifetime_token.hpp"
#include <functional>
#include <memory>
#include <string>
namespace acecode { class DesktopAccount; class SessionModelBinding; struct AppConfig; struct TuiState; }
namespace acecode::tui {
// The ACECode account of this terminal. Its models join those of config.json,
// and one of them starts when there is no other.
class TuiAccount {
public:
    struct Deps {
        std::shared_ptr<DesktopAccount> account; // Shared with requests that outlive this window.
        AppConfig& config;
        SessionModelBinding& binding;
        TuiState& state;
        std::weak_ptr<UiPostTarget> target;
        // Runs something in the plain terminal, without the interface.
        std::function<void(std::function<void()>)> in_terminal;
        std::function<void(const std::string& command)> run_command;
        std::function<void()> publish_config;
    };
    explicit TuiAccount(Deps deps) : deps_(std::move(deps)) {}
    // The model list of the service, without waiting for it.
    void refresh();
    // /login and /logout.
    void sign_in() { use_terminal(true); }
    void sign_out() { use_terminal(false); }
private:
    void use_terminal(bool in);
    void publish();
    void say(const std::string& text);
    const Deps deps_;
    LifetimeToken lifetime_;
};
}
