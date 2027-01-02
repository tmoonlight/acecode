#include "tui/app/tui_account.hpp"
#include "tui/tui_state.hpp"
#include "config/account_models.hpp"
#include "config/saved_models_revision.hpp"
#include "provider/auth/desktop_account.hpp"
#include "provider/auth/terminal_sign_in.hpp"
#include "provider/model_resolver.hpp"
#include "provider/session_model_binding.hpp"
#include "utils/abandonable_call.hpp"
namespace acecode::tui {
void TuiAccount::refresh() {
    spawn_owned_detached("account-models", [account = deps_.account, target = deps_.target, ref = lifetime_.ref(*this)] {
        account->command("refresh");
        if (const auto screen = target.lock())
            screen->post_task([ref] { ref.with([](TuiAccount& owner) { owner.publish(); }); });
    });
}
void TuiAccount::use_terminal(bool in) {
    // After the command that asked for it is done.
    const auto target = deps_.target.lock();
    if (!target) return;
    target->post_task([ref = lifetime_.ref(*this), in] {
        ref.with([in](TuiAccount& owner) {
            const auto account = owner.deps_.account;
            // Shared with the work, which runs before in_terminal returns.
            const auto done = std::make_shared<bool>(false);
            owner.deps_.in_terminal([account, done, in, locale = owner.deps_.config.ui.locale] {
                const auto terminal = standard_terminal(locale);
                *done = in ? acecode::sign_in(*account, terminal) : acecode::sign_out(*account, terminal);
                if (*done) announce_login();
            });
            owner.publish();
            const auto state = account->command("status");
            const auto& user = state.at("account");
            const auto name = user.is_object() ? user.value("username", std::string()) : std::string();
            if (!account->signed_in()) owner.say(u8"没有登录 ACECode 账号。用 /login 登录。");
            else if (!*done) owner.say(u8"仍登录着 " + name + u8"。");
            else owner.say(u8"已登录 " + name + u8"。用 /model 切换模型。");
        });
    });
}
void TuiAccount::publish() {
    auto& config = deps_.config;
    publish_desktop_catalog(config, deps_.account->catalog());
    if (deps_.publish_config) deps_.publish_config();
    // A model the service stopped listing stays in use: that is often over in a
    // minute. One of another account, or of nobody any more, cannot answer.
    const auto state = deps_.account->command("status");
    const auto& user = state.at("account");
    const auto own = account_model_name(user.is_object() ? user.value("id", std::int64_t{}) : 0, {});
    const auto current = deps_.binding.state_snapshot().name;
    if (deps_.binding.provider_snapshot() &&
        (!is_account_model_name(current) || current.rfind(own, 0) == 0)) return;
    const auto next = resolve_effective_model(config, std::nullopt, std::nullopt);
    if (!next.name.empty()) {
        deps_.run_command("/model " + next.name);
    } else if (!current.empty()) {
        deps_.binding.install_runtime_snapshot(nullptr, SessionModelState{}, current_saved_models_revision());
        std::lock_guard<std::mutex> lock(deps_.state.mu);
        deps_.state.status_line = "No model configured";
    }
}
void TuiAccount::say(const std::string& text) {
    {
        std::lock_guard<std::mutex> lock(deps_.state.mu);
        deps_.state.conversation.push_back({"system", text, false});
        deps_.state.chat_follow_tail = true;
    }
    if (const auto target = deps_.target.lock()) target->post_event(ftxui::Event::Custom);
}
}
