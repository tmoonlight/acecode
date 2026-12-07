#include "mcp_manager.hpp"
#include "config/mcp_config.hpp"
#include "utils/sha256.hpp"
#include "utils/abandonable_call.hpp"

// cpp-mcp's mcp_logger.h unconditionally defines LOG_DEBUG/LOG_INFO/LOG_ERROR
// macros that collide with our own acecode logger. Pull in mcp headers first,
// undef those macros, then include our logger so our definitions win inside
// this translation unit.
//
// Include mcp_sse_client.h before mcp_stdio_client.h: the former transitively
// pulls in httplib.h which needs winsock2.h on Windows, and winsock2.h must
// precede windows.h (included by mcp_stdio_client.h) to avoid redefinitions
// from the legacy winsock.h that <windows.h> drags in.
// mcp_streamable_http_client.h uses PIMPL and does not drag in httplib, so
// its position in this ordering is not load-bearing.
#include "mcp_sse_client.h"
#include "mcp_streamable_http_client.h"
#include "mcp_stdio_client.h"
#include "mcp_message.h"
#undef LOG_DEBUG
#undef LOG_INFO
#undef LOG_WARNING
#undef LOG_ERROR

#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <sstream>
#include <thread>
#include <utility>

namespace acecode {

namespace {

// Short tag used in McpServerInfo and log prefixes.
const char* transport_tag(McpTransport t) {
    switch (t) {
        case McpTransport::Stdio: return "stdio";
        case McpTransport::Sse:   return "sse";
        case McpTransport::Http:  return "http";
    }
    return "stdio";
}

#if defined(_WIN32)
// Quote one argv element for the Windows C runtime parser. Backslashes are
// doubled only when they precede a quote or the closing delimiter, so embedded
// quotes and trailing backslashes survive CommandLineToArgvW-style parsing.
std::string quote_windows_argv_element(const std::string& value) {
    std::string out;
    out.push_back('"');

    size_t backslashes = 0;
    for (char ch : value) {
        if (ch == '\\') {
            ++backslashes;
            continue;
        }
        if (ch == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
            backslashes = 0;
            continue;
        }
        out.append(backslashes, '\\');
        backslashes = 0;
        out.push_back(ch);
    }

    out.append(backslashes * 2, '\\');
    out.push_back('"');
    return out;
}
#endif

// Build the locator shown in status and logs. On Windows this representation
// also matches the stdio client's compatibility fallback for commands requiring
// shell; native executables receive the structured command and argv directly.
// POSIX keeps the existing space-joined behavior because cpp-mcp tokenizes it.
std::string build_stdio_command_line(const McpServerConfig& cfg) {
    std::ostringstream oss;
#if defined(_WIN32)
    oss << '"' << quote_windows_argv_element(cfg.command);
    for (const auto& a : cfg.args) {
        oss << ' ' << quote_windows_argv_element(a);
    }
    oss << '"';
#else
    oss << cfg.command;
    for (const auto& a : cfg.args) {
        oss << ' ' << a;
    }
#endif
    return oss.str();
}

struct ParsedMcpTool {
    std::string name;
    std::string description;
    mcp::json parameters_schema;
    bool is_read_only = false;
};

std::vector<ParsedMcpTool> parse_mcp_tools_response(const mcp::json& response_json) {
    mcp::json tools_json;
    if (response_json.contains("tools") && response_json["tools"].is_array()) {
        tools_json = response_json["tools"];
    } else if (response_json.is_array()) {
        tools_json = response_json;
    } else {
        return {};
    }

    std::vector<ParsedMcpTool> tools;
    tools.reserve(tools_json.size());
    for (const auto& tool_json : tools_json) {
        ParsedMcpTool tool;
        tool.name = tool_json.at("name").get<std::string>();
        tool.description = tool_json.at("description").get<std::string>();
        if (tool_json.contains("inputSchema")) {
            tool.parameters_schema = tool_json["inputSchema"];
        }

        const auto annotations = tool_json.find("annotations");
        if (annotations != tool_json.end() && annotations->is_object()) {
            const auto hint = annotations->find("readOnlyHint");
            tool.is_read_only = hint != annotations->end() &&
                                hint->is_boolean() &&
                                hint->get<bool>();
        }
        tools.push_back(std::move(tool));
    }
    return tools;
}

// Human-readable locator for sse/http entries.
std::string build_http_locator(const McpServerConfig& cfg) {
    std::string out = cfg.url;
    std::string ep = cfg.sse_endpoint;
    if (cfg.transport == McpTransport::Http && (ep.empty() || ep == "/sse")) {
        // "sse_endpoint" default is "/sse"; for Streamable HTTP show /mcp instead
        // so the displayed locator matches what the client will actually POST to.
        ep = "/mcp";
    }
    if (!ep.empty()) {
        if (out.empty() || out.back() != '/' || ep.front() != '/') {
            out += ep;
        } else {
            out += ep.substr(1);
        }
    }
    return out;
}

std::string extension_for_mcp_mime(const std::string& mime) {
    std::string lower = mime;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (lower == "image/jpeg" || lower == "image/jpg") return ".jpg";
    if (lower == "image/gif") return ".gif";
    if (lower == "image/webp") return ".webp";
    if (lower == "image/bmp") return ".bmp";
    return ".png";
}

std::string build_locator(const McpServerConfig& cfg) {
    return cfg.transport == McpTransport::Stdio
        ? build_stdio_command_line(cfg)
        : build_http_locator(cfg);
}

// Turn `headers` map into a "k1,k2,k3" listing for safe logging (no values).
std::string header_keys_summary(const std::map<std::string, std::string>& headers) {
    if (headers.empty()) return "";
    std::string out;
    bool first = true;
    for (const auto& [k, _] : headers) {
        if (!first) out += ",";
        out += k;
        first = false;
    }
    return out;
}

// Convert an acecode env-map into mcp::json. mcp::json is nlohmann::ordered_json,
// which constructs happily from string key/value pairs.
mcp::json env_map_to_mcp_json(const std::map<std::string, std::string>& env) {
    mcp::json out = mcp::json::object();
    for (const auto& [k, v] : env) {
        out[k] = v;
    }
    return out;
}

// Cross-json-type bridge: acecode tools store parameters as nlohmann::json
// while cpp-mcp exposes nlohmann::ordered_json. Serialize-then-parse is
// cheaper than teaching the types about each other and avoids ODR headaches.
nlohmann::json mcp_to_std(const mcp::json& j) {
    return nlohmann::json::parse(j.dump());
}

mcp::json std_to_mcp(const nlohmann::json& j) {
    return mcp::json::parse(j.dump());
}

void configure_cpp_mcp_logger() {
    // cpp-mcp logs info-level process lifecycle messages directly to stderr.
    // During TUI startup those bytes corrupt the already-rendered input area.
    // ACECode emits its own MCP status/log messages, so keep the vendored logger
    // quiet for normal lifecycle chatter.
    mcp::set_log_level(mcp::log_level::error);
}

McpServerState failure_state_for_message(const std::string& message) {
    std::string lower = message;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (lower.find("timeout") != std::string::npos ||
        lower.find("timed out") != std::string::npos) {
        return McpServerState::TimedOut;
    }
    return McpServerState::Failed;
}

} // namespace

struct McpManager::State {
    mutable std::mutex mu;
    mutable std::condition_variable cv;
    std::vector<ServerEntry> servers;
    std::vector<DiscoveredTool> discovered_tools;
    std::uint64_t generation_counter = 0;
    bool shutdown_done = false;
    StatusCallback status_callback;
};

McpManager::McpManager()
    : state_(std::make_shared<State>()) {
    configure_cpp_mcp_logger();
}

McpManager::~McpManager() {
    shutdown();
}

std::string McpManager::encode_server_id(const std::string& s) {
    if (s.rfind("project/", 0) == 0) return "p" + sha256_hex(s).substr(0, 16);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        const bool ascii_alphanumeric =
            (c >= '0' && c <= '9') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z');
        if (ascii_alphanumeric) {
            out.push_back(static_cast<char>(c));
        } else {
            // '_' is escaped as well, making the encoding unambiguous:
            // foo-bar -> foo_2dbar, foo_bar -> foo_5fbar.
            out.push_back('_');
            out.push_back(kHex[(c >> 4) & 0x0f]);
            out.push_back(kHex[c & 0x0f]);
        }
    }
    return out.empty() ? "empty" : out;
}

void McpManager::set_status_callback(StatusCallback callback) {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    state->status_callback = std::move(callback);
}

McpManager::ServerEntry* McpManager::find_entry_locked(const std::string& name) {
    for (auto& e : state_->servers) {
        if (e.name == name) return &e;
    }
    return nullptr;
}

McpManager::ConnectionSnapshot McpManager::snapshot_for_start_locked(ServerEntry& entry) {
    entry.generation = ++state_->generation_counter;
    entry.state = McpServerState::Starting;
    entry.error.clear();
    entry.client.reset();
    return ConnectionSnapshot{entry.name, entry.cfg, entry.command_line, entry.generation};
}

McpManager::ConnectionResult McpManager::connect_entry(ConnectionSnapshot snapshot) {
    ConnectionResult result;
    result.server_name = snapshot.server_name;
    result.generation = snapshot.generation;

    const std::string tag = std::string("[mcp:") + transport_tag(snapshot.cfg.transport) + "] ";
    LOG_INFO(tag + "Connecting to server '" + snapshot.server_name + "': " + snapshot.command_line);

    try {
        if (snapshot.cfg.transport == McpTransport::Stdio) {
#if defined(_WIN32)
            result.client = std::make_shared<mcp::stdio_client>(
                snapshot.cfg.command,
                snapshot.cfg.args,
                env_map_to_mcp_json(snapshot.cfg.env));
#else
            result.client = std::make_shared<mcp::stdio_client>(
                snapshot.command_line,
                env_map_to_mcp_json(snapshot.cfg.env));
#endif
        } else if (snapshot.cfg.transport == McpTransport::Sse) {
            // 不校验服务器证书,与其它出站 HTTPS 同一口径(openspec permissive-outbound-tls)。
            auto sse = std::make_shared<mcp::sse_client>(
                snapshot.cfg.url,
                snapshot.cfg.sse_endpoint,
                /*validate_certificates=*/false);
            for (const auto& [k, v] : snapshot.cfg.headers) {
                sse->set_header(k, v);
            }
            if (!snapshot.cfg.auth_token.empty()) {
                sse->set_auth_token(snapshot.cfg.auth_token);
            }
            if (snapshot.cfg.timeout_seconds > 0) {
                sse->set_timeout(snapshot.cfg.timeout_seconds);
            }
            const std::string auth_state = snapshot.cfg.auth_token.empty() ? "none" : "present";
            std::string hdr_keys = header_keys_summary(snapshot.cfg.headers);
            LOG_INFO(tag + "sse config for '" + snapshot.server_name +
                     "' auth=" + auth_state +
                     (hdr_keys.empty() ? "" : (" header_keys=" + hdr_keys)));
            result.client = std::move(sse);
        } else {
            std::string ep = snapshot.cfg.sse_endpoint;
            if (ep.empty() || ep == "/sse") {
                ep = "/mcp";
            }
            auto h = std::make_shared<mcp::streamable_http_client>(
                snapshot.cfg.url,
                ep,
                /*validate_certificates=*/false);
            for (const auto& [k, v] : snapshot.cfg.headers) {
                h->set_header(k, v);
            }
            if (!snapshot.cfg.auth_token.empty()) {
                h->set_auth_token(snapshot.cfg.auth_token);
            }
            if (snapshot.cfg.timeout_seconds > 0) {
                h->set_timeout(snapshot.cfg.timeout_seconds);
            }
            const std::string auth_state = snapshot.cfg.auth_token.empty() ? "none" : "present";
            std::string hdr_keys = header_keys_summary(snapshot.cfg.headers);
            LOG_INFO(tag + "http (streamable) config for '" + snapshot.server_name +
                     "' endpoint=" + ep +
                     " auth=" + auth_state +
                     (hdr_keys.empty() ? "" : (" header_keys=" + hdr_keys)));
            result.client = std::move(h);
        }
    } catch (const std::exception& e) {
        result.error = e.what();
        result.state = failure_state_for_message(result.error);
        LOG_ERROR(tag + "Failed to construct client for '" + snapshot.server_name + "': " + result.error);
        return result;
    }

    bool initialized = false;
    try {
        initialized = result.client->initialize("acecode", "0.1.1");
    } catch (const std::exception& e) {
        result.error = e.what();
        result.state = failure_state_for_message(result.error);
        LOG_ERROR(tag + "initialize() threw for '" + snapshot.server_name + "': " + result.error);
        return result;
    }

    if (!initialized) {
        result.error = "initialization failed";
        result.state = McpServerState::Failed;
        LOG_WARN(tag + "Skipping server '" + snapshot.server_name + "' (initialization failed)");
        return result;
    }

    std::vector<ParsedMcpTool> tools;
    try {
        tools = parse_mcp_tools_response(
            result.client->send_request("tools/list", {}).result);
    } catch (const std::exception& e) {
        result.error = e.what();
        result.state = failure_state_for_message(result.error);
        LOG_WARN(tag + "get_tools() threw for '" + snapshot.server_name + "': " + result.error);
        return result;
    }

    if (tools.empty()) {
        LOG_INFO(tag + "Server '" + snapshot.server_name + "' connected but exposed no tools");
    }

    result.tools.reserve(tools.size());
    for (const auto& t : tools) {
        DiscoveredTool dt;
        dt.server_name = snapshot.server_name;
        dt.original_tool_name = t.name;
        dt.qualified_name =
            "mcp_" + encode_server_id(snapshot.server_name) + "_" + t.name;
        if (dt.qualified_name.size() > 64) {
            const auto suffix = sha256_hex(dt.qualified_name).substr(0, 16);
            dt.qualified_name = dt.qualified_name.substr(0, 47) + "_" + suffix;
        }
        dt.definition.name = dt.qualified_name;
        dt.definition.description = t.description;
        dt.definition.parameters = mcp_to_std(t.parameters_schema);
        dt.is_read_only = t.is_read_only;
        result.tools.push_back(std::move(dt));
    }

    result.state = McpServerState::Connected;
    LOG_INFO(tag + "Server '" + snapshot.server_name + "' connected with " +
             std::to_string(tools.size()) + " tool(s)");
    return result;
}

void McpManager::publish_connection_result(const std::shared_ptr<State>& state,
                                           ConnectionResult result,
                                           ToolExecutor& executor) {
    StatusCallback callback;
    McpServerInfo info;
    bool should_notify = false;
    {
        std::lock_guard<std::mutex> lk(state->mu);
        if (state->shutdown_done) {
            return;
        }

        auto it = std::find_if(state->servers.begin(), state->servers.end(), [&](const ServerEntry& entry) {
            return entry.name == result.server_name;
        });
        if (it == state->servers.end() || it->generation != result.generation ||
            it->state != McpServerState::Starting) {
            return;
        }

        auto dt = state->discovered_tools.begin();
        while (dt != state->discovered_tools.end()) {
            if (dt->server_name == it->name) {
                executor.unregister_tool(dt->qualified_name, dt->server_name);
                dt = state->discovered_tools.erase(dt);
            } else {
                ++dt;
            }
        }

        it->client.reset();
        it->state = result.state;
        it->error = result.state == McpServerState::Connected ? std::string{} : result.error;

        if (result.state == McpServerState::Connected) {
            it->client = std::move(result.client);
            std::weak_ptr<State> weak_state = state;
            for (const auto& tool : result.tools) {
                ToolImpl impl;
                impl.definition = tool.definition;
                impl.is_read_only = tool.is_read_only;
                impl.source = ToolSource::Mcp;
                impl.source_owner = tool.server_name;
                impl.source_tool_name = tool.original_tool_name;
                const std::string server_name = tool.server_name;
                const std::string tool_name = tool.original_tool_name;
                impl.execute = [weak_state, server_name, tool_name, generation = result.generation](
                                   const std::string& args_json,
                                   const ToolContext& ctx) {
                    // ctx.abort_flag 指向 AgentLoop::abort_requested_,让用户的
                    // Esc/停止能打断阻塞中的 MCP 调用(invoke 内 100ms 轮询)。
                    return McpManager::invoke(weak_state, server_name, tool_name,
                                              args_json, ctx.abort_flag, generation);
                };
                if (executor.register_tool(impl)) {
                    state->discovered_tools.push_back(tool);
                } else {
                    LOG_WARN("[mcp] skipped colliding tool registration '" +
                             impl.definition.name + "' for server '" +
                             server_name + "'");
                }
            }
        }

        size_t tool_count = 0;
        for (const auto& tool : state->discovered_tools) {
            if (tool.server_name == it->name) ++tool_count;
        }
        info = McpServerInfo{
            it->name,
            it->state,
            tool_count,
            transport_tag(it->cfg.transport),
            it->command_line,
            it->error,
        };
        callback = state->status_callback;
        should_notify = true;
        state->cv.notify_all();
    }
    if (should_notify && callback) {
        callback(info);
    }
}

void McpManager::start_entry_async(ConnectionSnapshot snapshot, ToolExecutor& executor) {
    auto state = state_;
    const auto executor_ref = executor.lifetime_ref();
    spawn_owned_detached("mcp-connect",
        [state, snapshot = std::move(snapshot), executor_ref]() mutable {
            ConnectionResult result = connect_entry(std::move(snapshot));
            const auto name = result.server_name;
            const auto generation = result.generation;
            if (executor_ref.with([&](ToolExecutor& live_executor) {
                    publish_connection_result(state, std::move(result), live_executor);
                })) return;
            // The executor may disappear while connection/discovery is blocked.
            // Settle introspection without publishing into its destroyed registry.
            std::lock_guard<std::mutex> lock(state->mu);
            for (auto& entry : state->servers) {
                if (entry.name == name && entry.generation == generation &&
                    entry.state == McpServerState::Starting) {
                    entry.state = McpServerState::Cancelled;
                    entry.error = "tool executor no longer available";
                }
            }
            state->cv.notify_all();
        });
}

bool McpManager::connect_all(const AppConfig& cfg) {
    require_valid_mcp_config(serialize_mcp_config(cfg.mcp_servers));
    const auto servers = host_mcp_config(cfg.mcp_servers);
    if (servers.empty()) {
        LOG_INFO("[mcp] No MCP servers configured, skipping connection phase");
        return false;
    }

    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    if (!state->servers.empty()) {
        return true;
    }
    for (const auto& [name, srv_cfg] : servers) {
        ServerEntry entry;
        entry.name = name;
        entry.cfg = srv_cfg;
        entry.command_line = build_locator(srv_cfg);
        // 配置里 disabled=true 的 server 建成 Disabled 态,start_async 会跳过它
        // (全 app 不连接、不注册工具);entry 仍在册,便于 /api/mcp/toggle 运行时
        // enable 把它拉起来,无需重启 daemon。
        entry.state = srv_cfg.disabled ? McpServerState::Disabled
                                       : McpServerState::Failed;
        state->servers.push_back(std::move(entry));
    }

    return !state->servers.empty();
}

void McpManager::register_tools(ToolExecutor& executor) {
    start_async(executor);
}

void McpManager::reconcile_scope(
    const std::string& scope,
    const std::map<std::string, McpServerConfig>& servers,
    ToolExecutor& executor,
    const std::unordered_set<std::string>& keep_enabled) {
    require_valid_mcp_config(serialize_mcp_config(servers));
    const std::string canonical_scope = scope.empty() ? "" : mcp_project_root(scope);
    std::map<std::string, McpServerConfig> desired;
    for (const auto& [name, cfg] : (canonical_scope.empty() ? host_mcp_config(servers) : servers)) {
        desired.emplace(canonical_scope.empty() ? name
            : mcp_project_server_id(canonical_scope, name), cfg);
    }
    std::vector<ConnectionSnapshot> starts;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        if (state_->shutdown_done) return;
        for (auto it = state_->servers.begin(); it != state_->servers.end();) {
            if (it->scope != canonical_scope) { ++it; continue; }
            const auto next = desired.find(it->name);
            if (next != desired.end()) {
                const bool retained = keep_enabled.count(mcp_server_display_name(it->name)) != 0;
                auto comparable = it->cfg;
                if (retained) comparable.disabled = next->second.disabled;
                if (serialize_mcp_config({{"server", comparable}}) ==
                    serialize_mcp_config({{"server", next->second}})) {
                    it->cfg = next->second;
                    if (retained && it->state == McpServerState::Disabled)
                        starts.push_back(snapshot_for_start_locked(*it));
                    desired.erase(next);
                    ++it;
                    continue;
                }
            }
            teardown_locked(*it, executor);
            // Removing and recreating an entry must not reuse its generation.
            ++state_->generation_counter;
            it = state_->servers.erase(it);
        }
        for (const auto& [id, cfg] : desired) {
            ServerEntry entry;
            entry.name = id;
            entry.scope = canonical_scope;
            entry.cfg = cfg;
            entry.command_line = build_locator(cfg);
            entry.state = cfg.disabled ? McpServerState::Disabled : McpServerState::Failed;
            state_->servers.push_back(std::move(entry));
            if (!cfg.disabled || keep_enabled.count(mcp_server_display_name(id)))
                starts.push_back(snapshot_for_start_locked(state_->servers.back()));
        }
        state_->cv.notify_all();
    }
    for (auto& snapshot : starts) start_entry_async(std::move(snapshot), executor);
}

std::string McpManager::server_scope(const std::string& id) const {
    std::lock_guard<std::mutex> lock(state_->mu);
    for (const auto& entry : state_->servers) if (entry.name == id) return entry.scope;
    return {};
}

std::optional<McpServerConfig> McpManager::server_config(const std::string& id) const {
    std::lock_guard<std::mutex> lock(state_->mu);
    for (const auto& entry : state_->servers) if (entry.name == id) return entry.cfg;
    return std::nullopt;
}

void McpManager::start_async(ToolExecutor& executor) {
    std::vector<ConnectionSnapshot> snapshots;
    std::vector<McpServerInfo> updates;
    StatusCallback callback;
    {
        auto state = state_;
        std::lock_guard<std::mutex> lk(state->mu);
        if (state->shutdown_done) {
            return;
        }
        for (auto& entry : state->servers) {
            if (entry.state == McpServerState::Connected ||
                entry.state == McpServerState::Disabled ||
                entry.state == McpServerState::Starting) {
                continue;
            }
            snapshots.push_back(snapshot_for_start_locked(entry));
            updates.push_back(McpServerInfo{
                entry.name,
                entry.state,
                0,
                transport_tag(entry.cfg.transport),
                entry.command_line,
                entry.error,
            });
        }
        callback = state->status_callback;
        state->cv.notify_all();
    }

    if (callback) {
        for (const auto& update : updates) {
            callback(update);
        }
    }
    for (auto& snapshot : snapshots) {
        start_entry_async(std::move(snapshot), executor);
    }
}

void McpManager::teardown_locked(ServerEntry& entry, ToolExecutor& executor) {
    if (entry.client) {
        const std::string tag = std::string("[mcp:") + transport_tag(entry.cfg.transport) + "] ";
        LOG_INFO(tag + "Tearing down server '" + entry.name + "'");
        entry.client.reset();
    }
    auto it = state_->discovered_tools.begin();
    while (it != state_->discovered_tools.end()) {
        if (it->server_name == entry.name) {
            executor.unregister_tool(it->qualified_name, it->server_name);
            it = state_->discovered_tools.erase(it);
        } else {
            ++it;
        }
    }
}

bool McpManager::disable(const std::string& name, ToolExecutor& executor) {
    StatusCallback callback;
    McpServerInfo info;
    {
        auto state = state_;
        std::lock_guard<std::mutex> lk(state->mu);
        auto* entry = find_entry_locked(name);
        if (!entry) return false;
        if (entry->state == McpServerState::Disabled) return false;
        teardown_locked(*entry, executor);
        entry->generation = ++state->generation_counter;
        entry->state = McpServerState::Disabled;
        entry->error.clear();
        info = McpServerInfo{
            entry->name,
            entry->state,
            0,
            transport_tag(entry->cfg.transport),
            entry->command_line,
            entry->error,
        };
        callback = state->status_callback;
        state->cv.notify_all();
    }
    if (callback) {
        callback(info);
    }
    return true;
}

bool McpManager::enable(const std::string& name, ToolExecutor& executor) {
    ConnectionSnapshot snapshot;
    McpServerInfo info;
    StatusCallback callback;
    bool should_start = false;
    {
        auto state = state_;
        std::lock_guard<std::mutex> lk(state->mu);
        auto* entry = find_entry_locked(name);
        if (!entry) return false;
        if (entry->state == McpServerState::Connected || entry->state == McpServerState::Starting) {
            return false;
        }
        snapshot = snapshot_for_start_locked(*entry);
        info = McpServerInfo{
            entry->name,
            entry->state,
            0,
            transport_tag(entry->cfg.transport),
            entry->command_line,
            entry->error,
        };
        callback = state->status_callback;
        should_start = true;
        state->cv.notify_all();
    }
    if (should_start) {
        if (callback) {
            callback(info);
        }
        start_entry_async(std::move(snapshot), executor);
    }
    return should_start;
}

bool McpManager::reconnect(const std::string& name, ToolExecutor& executor) {
    ConnectionSnapshot snapshot;
    McpServerInfo info;
    StatusCallback callback;
    bool should_start = false;
    {
        auto state = state_;
        std::lock_guard<std::mutex> lk(state->mu);
        auto* entry = find_entry_locked(name);
        if (!entry) return false;
        teardown_locked(*entry, executor);
        snapshot = snapshot_for_start_locked(*entry);
        info = McpServerInfo{
            entry->name,
            entry->state,
            0,
            transport_tag(entry->cfg.transport),
            entry->command_line,
            entry->error,
        };
        callback = state->status_callback;
        should_start = true;
        state->cv.notify_all();
    }
    if (should_start) {
        if (callback) {
            callback(info);
        }
        start_entry_async(std::move(snapshot), executor);
    }
    return should_start;
}

std::vector<McpServerInfo> McpManager::list_servers() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    std::vector<McpServerInfo> out;
    out.reserve(state->servers.size());
    for (const auto& e : state->servers) {
        size_t tc = 0;
        for (const auto& dt : state->discovered_tools) {
            if (dt.server_name == e.name) ++tc;
        }
        out.push_back({e.name, e.state, tc, transport_tag(e.cfg.transport), e.command_line, e.error});
    }
    return out;
}

std::vector<std::pair<std::string, std::vector<ToolDef>>>
McpManager::list_tools_by_server() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    std::vector<std::pair<std::string, std::vector<ToolDef>>> out;
    out.reserve(state->servers.size());
    for (const auto& e : state->servers) {
        std::vector<ToolDef> defs;
        for (const auto& dt : state->discovered_tools) {
            if (dt.server_name == e.name) defs.push_back(dt.definition);
        }
        out.emplace_back(e.name, std::move(defs));
    }
    return out;
}

bool McpManager::has_server(const std::string& name) const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    for (const auto& e : state->servers) {
        if (e.name == name) return true;
    }
    return false;
}

std::vector<std::string> McpManager::server_names() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    std::vector<std::string> out;
    out.reserve(state->servers.size());
    for (const auto& e : state->servers) out.push_back(e.name);
    return out;
}

size_t McpManager::connected_server_count() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    size_t n = 0;
    for (const auto& e : state->servers) {
        if (e.state == McpServerState::Connected) ++n;
    }
    return n;
}

size_t McpManager::configured_server_count() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    return state->servers.size();
}

size_t McpManager::discovered_tool_count() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    return state->discovered_tools.size();
}

bool McpManager::has_starting_servers() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    for (const auto& e : state->servers) {
        if (e.state == McpServerState::Starting) return true;
    }
    return false;
}

bool McpManager::wait_for_startup_settled(std::chrono::milliseconds timeout) const {
    auto state = state_;
    std::unique_lock<std::mutex> lk(state->mu);
    return state->cv.wait_for(lk, timeout, [&]() {
        if (state->shutdown_done) return true;
        for (const auto& e : state->servers) {
            if (e.state == McpServerState::Starting) return false;
        }
        return true;
    });
}

ToolResult McpManager::invoke(const std::weak_ptr<State>& weak_state,
                              const std::string& server_name,
                              const std::string& tool_name,
                              const std::string& arguments_json,
                              const std::atomic<bool>* abort_flag,
                              std::uint64_t generation) {
    auto state = weak_state.lock();
    if (!state) {
        return ToolResult{"[Error] MCP manager is no longer available", false};
    }

    std::shared_ptr<mcp::client> client;
    std::string tag = "[mcp] ";
    {
        std::lock_guard<std::mutex> lk(state->mu);
        for (const auto& s : state->servers) {
            if (s.name == server_name && s.generation == generation) {
                client = s.client;
                tag = std::string("[mcp:") + transport_tag(s.cfg.transport) + "] ";
                break;
            }
        }
    }
    if (!client) {
        return ToolResult{"[Error] MCP server '" + server_name + "' is not connected", false};
    }

    mcp::json args_mcp;
    try {
        if (arguments_json.empty()) {
            args_mcp = mcp::json::object();
        } else {
            args_mcp = mcp::json::parse(arguments_json);
        }
    } catch (const std::exception& e) {
        return ToolResult{std::string("[Error] Invalid arguments JSON: ") + e.what(), false};
    }

    // 阻塞的 JSON-RPC 调用 + 结果整形,在 detached 工作线程里执行。
    // cpp-mcp 的 send_request 是单次 60s 硬等,若在本线程直接调用,用户的
    // Esc/停止在整个工具调用期间完全失效(实测 windows-mcp 的 Snapshot 一次
    // 30+ 秒:daemon 表现为「点停止提示已终止,busy 却持续到工具自己返回」,
    // 2026-07-10 日志复盘)。本线程 100ms 粒度轮询 abort_flag,置位立即返回
    // [Aborted];迟到的响应写进 box 后被整体丢弃(shared_ptr 保活,工作线程
    // 最多再活到库内 60s 超时,有界)。MCP 协议的 notifications/cancelled
    // 需要拿到请求 id,cpp-mcp 不暴露,server 端任其自然跑完。
    auto blocking_call = [client, server_name, tool_name, args_mcp, tag]() -> ToolResult {
        try {
            mcp::json result = client->call_tool(tool_name, args_mcp);
            bool is_error = false;
            if (result.contains("isError") && result["isError"].is_boolean()) {
                is_error = result["isError"].get<bool>();
            }
            std::string out;
            nlohmann::json attachments = nlohmann::json::array();
            if (result.contains("content") && result["content"].is_array()) {
                std::ostringstream oss;
                int image_index = 1;
                for (const auto& item : result["content"]) {
                    if (item.is_object() && item.contains("type") && item["type"] == "text" &&
                        item.contains("text") && item["text"].is_string()) {
                        if (!oss.str().empty()) oss << '\n';
                        oss << item["text"].get<std::string>();
                    } else if (item.is_object() && item.contains("type") && item["type"] == "image" &&
                               item.contains("data") && item["data"].is_string()) {
                        const std::string mime = item.value("mimeType", item.value("mime_type", std::string{"image/png"}));
                        std::string name = item.value("name", std::string{});
                        if (name.empty()) {
                            name = "mcp_image_" + std::to_string(image_index) + extension_for_mcp_mime(mime);
                        }
                        attachments.push_back(nlohmann::json{
                            {"name", name},
                            {"mime_type", mime},
                            {"data_url", "data:" + mime + ";base64," + item["data"].get<std::string>()},
                        });
                        image_index++;
                    }
                }
                out = oss.str();
                if (out.empty()) out = result.dump();
            } else {
                out = result.dump();
            }
            ToolResult tool_result{out, !is_error};
            if (!attachments.empty()) tool_result.attachments = std::move(attachments);
            return tool_result;
        } catch (const mcp::mcp_exception& e) {
            LOG_ERROR(tag + "call_tool('" + server_name + "', '" + tool_name + "') mcp_exception: " + e.what());
            return ToolResult{std::string("[Error] MCP call failed: ") + e.what(), false};
        } catch (const std::exception& e) {
            LOG_ERROR(tag + "call_tool('" + server_name + "', '" + tool_name + "') exception: " + e.what());
            return ToolResult{std::string("[Error] MCP call failed: ") + e.what(), false};
        }
    };

    auto result = run_abandonable<ToolResult>(std::move(blocking_call), abort_flag);
    if (result) return std::move(*result);
    LOG_INFO(tag + "call_tool('" + server_name + "', '" + tool_name +
             "') abandoned by user abort");
    return ToolResult{
        "[Aborted] MCP tool call abandoned because the user aborted the "
        "turn; the server may still finish it in the background.",
        false};
}

void McpManager::shutdown() {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    if (state->shutdown_done) return;
    state->shutdown_done = true;
    state->status_callback = {};
    for (auto& s : state->servers) {
        const std::string tag = std::string("[mcp:") + transport_tag(s.cfg.transport) + "] ";
        try {
            if (s.client) {
                LOG_INFO(tag + "Shutting down server '" + s.name + "'");
                s.client.reset();
            }
        } catch (const std::exception& e) {
            LOG_WARN(tag + "Exception while killing server '" + s.name + "': " + e.what());
        } catch (...) {
            LOG_WARN(tag + "Unknown exception while killing server '" + s.name + "'");
        }
    }
    state->servers.clear();
    state->discovered_tools.clear();
    state->cv.notify_all();
}

std::vector<ToolDef> McpManager::get_tool_definitions() const {
    auto state = state_;
    std::lock_guard<std::mutex> lk(state->mu);
    std::vector<ToolDef> defs;
    defs.reserve(state->discovered_tools.size());
    for (const auto& dt : state->discovered_tools) {
        defs.push_back(dt.definition);
    }
    return defs;
}

} // namespace acecode
