#include "account_cli.hpp"
#include "config/config.hpp"
#include "network/proxy_resolver.hpp"
#include "provider/auth/desktop_account.hpp"
#include "provider/auth/terminal_sign_in.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"

namespace acecode::cli {
namespace {
int change_login(bool (*change)(DesktopAccount&, const SignInTerminal&)) {
    Logger::instance().init_with_rotation(get_logs_dir(), "account", /*mirror_stderr=*/false);
    const auto config = load_config();
    network::proxy_resolver().init(config.network);
    if (!change(*DesktopAccount::open(), standard_terminal(config.ui.locale))) return 1;
    announce_login();
    return 0;
}
} // namespace

int run_login() { return change_login(sign_in); }
int run_logout() { return change_login(sign_out); }
} // namespace acecode::cli
