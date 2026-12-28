#include "agent_browser_host_linux.hpp"

#include "agent_browser_host_common.hpp"
#include "ipc/agent_browser_store_state.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <utility>

namespace acecode::desktop {
using namespace agent_browser_common;
using nlohmann::json;

namespace {

AgentBrowserCookieStoreKey session_store(const std::string& session_id) {
    return {AgentBrowserCookieStoreKind::Session, session_id};
}

void drop_values(std::vector<std::string>& values, const std::set<std::string>& dropped) {
    values.erase(std::remove_if(values.begin(), values.end(),
                                [&dropped](const std::string& value) {
                                    return dropped.count(value) != 0;
                                }),
                 values.end());
}

// 按会话的存储已经删掉,从状态文件里撤掉对应的记录。
void forget_session_stores(const std::set<std::string>& session_ids) {
    if (session_ids.empty()) return;
    update_agent_browser_store_state([&session_ids](AgentBrowserStoreState& state) {
        drop_values(state.pending_deletions, session_ids);
        drop_values(state.session_stores, session_ids);
        drop_values(state.pending_wipe, session_ids);
        return true;
    });
}

// Network.getAllCookies 的一条 -> Network.setCookies 的参数。
json cookie_parameter(const json& cookie) {
    json parameter;
    for (const auto* key : {"name", "value", "path", "secure", "httpOnly", "sameSite", "priority",
                            "sourceScheme", "sourcePort", "partitionKey"}) {
        if (cookie.contains(key)) parameter[key] = cookie[key];
    }
    if (!cookie.value("session", false) && cookie.contains("expires")) {
        parameter["expires"] = cookie["expires"];
    }
    const std::string domain = cookie.value("domain", "");
    if (!domain.empty() && domain.front() == '.') {
        parameter["domain"] = domain;
    } else {
        // 只属于这一台主机的 Cookie 要用网址表达,写成 domain 会变成对子域名也有效。
        parameter["url"] = (cookie.value("secure", false) ? "https://" : "http://") + domain +
                           cookie.value("path", "/");
    }
    return parameter;
}

} // namespace

void AgentBrowserHost::Impl::run_startup_store_tasks() {
    // 这时浏览器还没用过这些目录,直接删。
    const auto state = read_agent_browser_store_state();
    cookie_mode = effective_agent_browser_cookie_mode(state.cookie_mode);
    profiles.remove_leftovers();
    std::set<std::string> removed(state.pending_wipe.begin(), state.pending_wipe.end());
    removed.insert(state.pending_deletions.begin(), state.pending_deletions.end());
    for (const auto& session_id : removed) profiles.clear(session_store(session_id));
    forget_session_stores(removed);
    if (state.shared_wipe_pending) {
        profiles.clear({});
        update_agent_browser_store_state([](AgentBrowserStoreState& current) {
            current.shared_wipe_pending = false;
            return true;
        });
    }
    LOG_INFO(std::string("[agent-browser] cookie mode: ") +
             agent_browser_cookie_mode_name(cookie_mode));
}

std::string AgentBrowserHost::Impl::prepare_store(const AgentBrowserCookieStoreKey& key) {
    if (key.kind != AgentBrowserCookieStoreKind::Session ||
        !prepared_sessions.insert(key.session_id).second) {
        return {};
    }
    const auto preparation =
        prepare_agent_browser_session_store(key.session_id, read_agent_browser_store_state());
    if (preparation.wipe_first) clear_store(key);
    if (!update_agent_browser_store_state([&key](AgentBrowserStoreState& state) {
            apply_agent_browser_session_store_preparation(key.session_id, state);
            return true;
        })) {
        LOG_WARN("[agent-browser] failed to record cookie store " + key.session_id);
    }
    return preparation.seed_from;
}

void AgentBrowserHost::Impl::seed_cookies(const std::string& parent_session_id,
                                          const std::shared_ptr<LinuxChromiumView>& target,
                                          std::function<void()> done) {
    // 复制不成只影响这个会话要不要重新登录,不拦着打开页面。
    const auto copy = [target, done, parent_session_id](
                          const std::shared_ptr<LinuxChromiumView>& source) {
        // 不能用 Storage.getCookies / setCookies:它们操作的是最近活动的那个身份,不是这一页的。
        // source 可能是临时视图,由回调留到读完。
        source->send_command("Network.getAllCookies", "{}",
            [source, target, done, parent_session_id](bool ok, const std::string& result) {
                const auto response = json::parse(result, nullptr, false);
                json cookies = json::array();
                if (ok && response.is_object()) {
                    for (const auto& cookie : response.value("cookies", json::array())) {
                        cookies.push_back(cookie_parameter(cookie));
                    }
                }
                if (cookies.empty()) {
                    done();
                    return;
                }
                const auto count = cookies.size();
                target->send_command("Network.setCookies", json{{"cookies", cookies}}.dump(),
                    [done, count, parent_session_id](bool stored, const std::string& message) {
                        if (stored) {
                            LOG_INFO("[agent-browser] copied " + std::to_string(count) +
                                     " cookie(s) from session " + parent_session_id);
                        } else {
                            LOG_WARN("[agent-browser] failed to copy cookies: " + message);
                        }
                        done();
                    });
            });
    };
    const auto parent = session_store(parent_session_id);
    for (const auto& [id, page] : pages) {
        if (page->webview && page->store == parent) {
            copy(page->webview);
            return;
        }
    }
    if (!profiles.exists(parent)) {
        done();
        return;
    }
    webview->create_view(profiles.directory(parent),
                         [copy, done](const std::shared_ptr<LinuxChromiumView>& view) {
                             view ? copy(view) : done();
                         });
}

void AgentBrowserHost::Impl::ensure_until_quit_keepalive() {
    if (until_quit_keepalive || until_quit_keepalive_requested) return;
    until_quit_keepalive_requested = true;
    webview->create_view(profiles.directory({AgentBrowserCookieStoreKind::UntilQuit, {}}),
        [weak = weak_from_this()](std::shared_ptr<LinuxChromiumView> view) {
            const auto self = weak.lock();
            // 期间切走了档位就不要了。
            if (!self || !std::exchange(self->until_quit_keepalive_requested, false)) return;
            self->until_quit_keepalive = std::move(view);
        });
}

std::vector<AgentBrowserPageStoreBinding> AgentBrowserHost::Impl::page_store_bindings() const {
    std::vector<AgentBrowserPageStoreBinding> bindings;
    for (const auto& id : directory.ordered_page_ids()) {
        if (const auto page = find_page(id)) bindings.push_back({id, page->state.owner, page->store});
    }
    return bindings;
}

bool AgentBrowserHost::Impl::set_cookie_mode(const std::string& name, std::string* error) {
    const auto mode = agent_browser_cookie_mode_from_name(name);
    if (!webview || !mode) {
        assign_error(error, webview ? "unknown Agent Browser cookie mode: " + name : host_state.error);
        return false;
    }
    const auto plan = plan_agent_browser_cookie_mode_switch(cookie_mode, *mode);
    std::set<std::string> wiped_sessions;
    // 先记账再动手:中途退出时下次启动补做。
    const bool persisted = update_agent_browser_store_state(
        [&mode, &plan, &wiped_sessions](AgentBrowserStoreState& state) {
        state.cookie_mode = agent_browser_cookie_mode_name(*mode);
        if (plan.mark_session_stores_for_wipe) {
            state.pending_wipe.insert(state.pending_wipe.end(), state.session_stores.begin(),
                                      state.session_stores.end());
            wiped_sessions.insert(state.session_stores.begin(), state.session_stores.end());
        }
        if (plan.clear_shared_now) state.shared_wipe_pending = true;
        return true;
    });
    if (!persisted) {
        assign_error(error, "failed to save the Agent Browser cookie setting");
        return false;
    }
    if (!plan.changed) return true;

    const auto affected = agent_browser_pages_to_rebuild(page_store_bindings(), *mode);
    const auto previous = std::exchange(cookie_mode, *mode);
    for (const auto& id : affected) close_view(find_page(id));
    if (plan.release_until_quit_store) {
        until_quit_keepalive_requested = false;
        until_quit_keepalive.reset();
        clear_store({AgentBrowserCookieStoreKind::UntilQuit, {}});
    }
    if (plan.clear_shared_now) {
        clear_store({});
        update_agent_browser_store_state([](AgentBrowserStoreState& state) {
            state.shared_wipe_pending = false;
            return true;
        });
    }
    if (plan.mark_session_stores_for_wipe) {
        prepared_sessions.clear();
        for (const auto& session_id : wiped_sessions) clear_store(session_store(session_id));
        forget_session_stores(wiped_sessions);
    }
    for (const auto& id : affected) rebuild_page(find_page(id));
    LOG_INFO(std::string("[agent-browser] cookie mode ") + agent_browser_cookie_mode_name(previous) +
             " -> " + agent_browser_cookie_mode_name(cookie_mode) + "; rebuilt " +
             std::to_string(affected.size()) + " page(s)");
    AgentBrowserStorageEvent event;
    event.type = "cookie_mode_changed";
    emit_storage_event(std::move(event));
    return true;
}

bool AgentBrowserHost::Impl::clear_browsing_data(const std::string& page_id, std::string* error) {
    const auto page = find_page(page_id);
    if (!page) {
        assign_error(error, "Agent Browser page was not found");
        return false;
    }
    const auto key = page->store;
    std::vector<PagePtr> affected;
    for (const auto& [id, candidate] : pages) {
        if (candidate->store == key) affected.push_back(candidate);
    }
    // 换一份全新的存储,用着它的页面重新打开(agent_browser_linux_profiles.hpp)。
    for (const auto& candidate : affected) close_view(candidate);
    if (key.kind == AgentBrowserCookieStoreKind::UntilQuit) {
        until_quit_keepalive_requested = false;
        until_quit_keepalive.reset();
    }
    clear_store(key);
    for (const auto& candidate : affected) rebuild_page(candidate);
    LOG_INFO("[agent-browser] browsing data cleared: " + key.id());
    AgentBrowserStorageEvent event;
    event.type = "browsing_data_cleared";
    event.store = key.id();
    event.page_id = page_id;
    emit_storage_event(std::move(event));
    return true;
}

void AgentBrowserHost::Impl::process_store_tasks() {
    if (!webview) return;
    const auto state = read_agent_browser_store_state();
    const std::set<std::string> deleted(state.pending_deletions.begin(),
                                        state.pending_deletions.end());
    for (const auto& session_id : deleted) {
        for (const auto& page_id :
             agent_browser_pages_of_root_session(page_store_bindings(), session_id)) {
            close_page(page_id, nullptr, nullptr);
        }
        prepared_sessions.erase(session_id);
        clear_store(session_store(session_id));
    }
    forget_session_stores(deleted);
    for (const auto& session_id : deleted) {
        AgentBrowserStorageEvent event;
        event.type = "session_store_deleted";
        event.store = session_store(session_id).id();
        emit_storage_event(std::move(event));
    }
}

void AgentBrowserHost::Impl::clear_store(const AgentBrowserCookieStoreKey& key) {
    constexpr unsigned int kSecondPassMs = 5000;
    profiles.clear(key);
    run_later(kSecondPassMs, [weak = weak_from_this()] {
        if (const auto self = weak.lock()) self->profiles.remove_stale();
    });
}

void AgentBrowserHost::Impl::emit_storage_event(AgentBrowserStorageEvent event) const {
    if (event.cookie_mode.empty()) event.cookie_mode = agent_browser_cookie_mode_name(cookie_mode);
    if (storage_handler) storage_handler(event);
}

} // namespace acecode::desktop
