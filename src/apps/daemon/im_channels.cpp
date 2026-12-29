#include "im_channels.hpp"

#include "channels/core/figure_renderer.hpp"
#include "channels/core/history_text.hpp"
#include "channels/core/plugin_platforms.hpp"
#include "config/config.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_options.hpp"
#include "platform/process/os_process.hpp"
#include "utils/logger.hpp"
#include "remote_control/channel_session_events.hpp"
#include "session/session_history_page.hpp"
#include "session/session_storage.hpp"
#include "session_host/session_registry.hpp"
#include "skills/opencode_command.hpp"
#include "skills/skill_command_expander.hpp"
#include "skills/skill_registry.hpp"
#include "utils/encoding.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"
#include "web/handlers/models_handler.hpp"
#include "web/handlers/opencode_command_expander.hpp"
#include "web/session_reference_context.hpp"
#include "workspace/workspace_registry.hpp"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <unordered_set>

namespace acecode::daemon {

namespace {

// 插件带来的命令与技能,按名称排序(同一插件的排在一起);同名时留命令,与执行时的展开顺序一致。
// 文字来自第三方文件,坏字节在这里换掉,免得一个插件让整条 /help 发不出去。
std::vector<channels::core::PluginCommandEntry> plugin_command_entries(const SkillRegistry& skills,
                                                                       const std::string& cwd) {
    std::map<std::string, channels::core::PluginCommandEntry> entries;
    for (const auto& command : load_plugin_commands(cwd)) {
        const auto name = ensure_utf8(command.name);
        entries.emplace(name, channels::core::PluginCommandEntry{name, ensure_utf8(command.argument_hint),
                                                                 ensure_utf8(command.description)});
    }
    for (const auto& skill : skills.list()) {
        if (skill.plugin.empty()) continue;
        // 名字里有空格的技能敲不出来,换成等价的命令键。
        const bool typeable = skill.name.find_first_of(" \t") == std::string::npos;
        const auto name = ensure_utf8(typeable ? skill.name : skill.command_key);
        entries.emplace(name, channels::core::PluginCommandEntry{name, {}, ensure_utf8(skill.description)});
    }
    std::vector<channels::core::PluginCommandEntry> result;
    result.reserve(entries.size());
    for (auto& [name, entry] : entries) result.push_back(std::move(entry));
    return result;
}

} // namespace

std::filesystem::path im_channels_root() { return path_from_utf8(get_acecode_dir()) / "channels"; }

std::unique_ptr<channels::core::ChannelHost> make_im_channel_host(ImChannelDeps deps) {
    channels::core::HostServices services;
    auto& conversation = services.conversation;
    auto* registry = deps.registry;
    auto* client = deps.client;
    auto* config = deps.config;
    auto* config_mu = deps.config_mu;

    conversation.sessions = client;
    conversation.pending_permissions = [registry](const std::string& id) {
        auto entry = registry->acquire(id);
        return entry && entry->prompter ? entry->prompter->snapshot_pending_requests()
                                        : std::vector<nlohmann::json>{};
    };
    conversation.session_cwd = [registry](const std::string& id) {
        auto entry = registry->acquire(id);
        return entry ? entry->cwd : std::string{};
    };
    conversation.catalog = std::move(deps.catalog);
    // 各平台共享通道宿主的只读扫描缓存，空工作区也会出现在列表里。
    auto workspaces = std::make_shared<desktop::WorkspaceRegistry>();
    const auto projects = path_to_utf8(path_from_utf8(get_acecode_dir()) / "projects");
    conversation.list_workspaces = [workspaces, projects] {
        workspaces->scan(projects);
        std::vector<channels::core::WorkspaceListing> result;
        for (auto& entry : workspaces->list())
            result.push_back({std::move(entry.hash), std::move(entry.cwd), std::move(entry.name)});
        return result;
    };
    conversation.resume_target = [client](const rc::RcSessionTarget& target) {
        return rc::resume_session_target_exact(*client, target);
    };
    conversation.model_names = [config, config_mu] {
        std::vector<std::string> names;
        std::shared_lock<std::shared_mutex> lock(*config_mu);
        for (const auto& model : config->saved_models) names.push_back(model.name);
        return names;
    };
    conversation.switch_model = [config, config_mu, registry](const std::string& id, const std::string& name,
                                                              std::string* error) {
        std::optional<ModelProfile> profile;
        {
            std::shared_lock<std::shared_mutex> lock(*config_mu);
            profile = web::find_model_by_name(*config, name);
        }
        if (!profile) {
            if (error) *error = "没有名为 " + name + " 的模型";
            return false;
        }
        return registry->switch_model(id, *profile, nullptr, error);
    };
    conversation.set_permission_mode = [registry](const std::string& id, const std::string& mode) {
        const auto parsed = PermissionManager::parse_mode_name(mode);
        return parsed && registry->set_permission_mode(id, *parsed);
    };
    conversation.model_state = [registry](const std::string& id) { return registry->current_model_state(id); };
    conversation.set_reasoning_effort = [registry](const std::string& id,
                                                  const std::optional<std::string>& effort,
                                                  std::string* error) -> std::optional<SessionModelState> {
        const auto result = registry->set_reasoning_effort(id, effort);
        if (result.status == SessionReasoningStatus::Updated) return result.state;
        if (error) {
            switch (result.status) {
                case SessionReasoningStatus::InvalidEffort: *error = "当前模型不支持该 effort 档位"; break;
                case SessionReasoningStatus::UnknownSession: *error = "会话不存在"; break;
                case SessionReasoningStatus::Unavailable: *error = "当前会话模型不可用"; break;
                default: *error = "更新思考深度失败,原设置已保留"; break;
            }
        }
        return std::nullopt;
    };
    // 与 Web 输入相同的展开顺序:先 opencode 命令,再技能命令。
    conversation.expand_skill = [config, config_mu, registry](const std::string& id, const std::string& text) {
        if (auto entry = registry->acquire(id); entry && !entry->cwd.empty()) {
            std::shared_lock<std::shared_mutex> lock(*config_mu);
            auto command = web::try_expand_opencode_command(text, *config, entry->cwd);
            if (command.expanded) return command.text;
        }
        if (auto skills = registry->skill_registry_snapshot(id)) {
            auto skill = web::try_expand_skill_command(text, *skills);
            if (skill.expanded) return skill.text;
        }
        return text;
    };
    conversation.side_question = [registry](const std::string& id, const std::string& question,
                                            SideChatCancellation& cancellation) {
        // 与 Desktop 侧边对话同一个只读工具循环;IM 不需要流式进度。
        return registry->stream_side_chat(id, question, {}, cancellation, {}, {}).response;
    };
    conversation.list_skills = [config, config_mu, registry](const std::string& id) {
        std::vector<channels::core::SkillListing> listing;
        std::set<std::string> seen;
        if (auto skills = registry->skill_registry_snapshot(id)) {
            for (const auto& skill : skills->list())
                if (seen.insert(skill.name).second) listing.push_back({skill.name, skill.description});
        }
        // 项目命令、插件命令与技能一样以 /名称 调用。无工作区会话(IM 默认就是)没有项目命令,只有插件的。
        if (auto entry = registry->acquire(id); entry && !entry->cwd.empty()) {
            std::vector<OpencodeCommandInfo> commands;
            if (entry->no_workspace) {
                commands = load_plugin_commands(entry->cwd);
            } else {
                AppConfig snapshot;
                {
                    std::shared_lock<std::shared_mutex> lock(*config_mu);
                    snapshot = *config;
                }
                commands = load_opencode_commands(snapshot, entry->cwd);
            }
            for (const auto& command : commands)
                if (!is_web_reserved_builtin_command(command.name) && seen.insert(command.name).second)
                    listing.push_back({command.name, command.description});
        }
        return listing;
    };
    conversation.plugin_commands = [config, config_mu, registry](const std::string& id) {
        if (auto entry = id.empty() ? nullptr : registry->acquire(id))
            if (auto skills = registry->skill_registry_snapshot(id)) return plugin_command_entries(*skills, entry->cwd);
        // 还没有会话:不带扫描根的注册表里只有全局启用的插件技能,技能的停用设置照样生效。
        SkillRegistry skills;
        {
            std::shared_lock<std::shared_mutex> lock(*config_mu);
            const auto& settings = config->skills;
            std::optional<std::unordered_set<std::string>> allowed;
            if (settings.allowed) allowed.emplace(settings.allowed->begin(), settings.allowed->end());
            skills.set_disabled(std::unordered_set<std::string>(settings.disabled.begin(), settings.disabled.end()));
            skills.set_allowed(std::move(allowed));
        }
        return plugin_command_entries(skills, {});
    };
    conversation.reference_sessions =
        [](const std::string& current_id, const std::vector<rc::RcSessionTarget>& targets, const std::string& text,
           std::string* error) -> std::optional<channels::core::SessionReferenceExpansion> {
        std::vector<web::ResolvedSessionReference> resolved;
        for (const auto& target : targets) {
            if (target.session_id == current_id) continue;
            web::ResolvedSessionReference item;
            item.descriptor.session_id = target.session_id;
            item.descriptor.no_workspace = target.no_workspace;
            item.descriptor.workspace_hash = target.no_workspace ? std::string{} : target.workspace_hash;
            item.descriptor.title = target.title.empty() ? target.summary : target.title;
            item.descriptor.workspace_name = target.no_workspace ? std::string("Task") : target.workspace_label;
            try {
                // 只读最近一页:拼进提示词的部分本来就有上限(每个会话 24 KiB),不必整份读入大会话。
                const auto files = SessionStorage::find_session_files(SessionStorage::get_project_dir(target.cwd),
                                                                      target.session_id);
                if (!files.empty()) {
                    SessionHistoryRequest request;
                    request.limit = kHistoryDefaultLimit;
                    for (auto& row : load_session_history_page(files.front().jsonl_path, request).messages)
                        item.messages.push_back(std::move(row.message));
                }
            } catch (const std::exception& e) {
                LOG_WARN("[channels] cannot read referenced session " + target.session_id + ": " + e.what());
                if (error) *error = "读取会话「" + item.descriptor.title + "」失败";
                return std::nullopt;
            }
            resolved.push_back(std::move(item));
        }
        const auto context = web::build_session_reference_prompt_context(resolved);
        channels::core::SessionReferenceExpansion expansion;
        expansion.text = web::build_session_reference_augmented_prompt(context, text);
        expansion.meta = context.meta;
        return expansion;
    };
    // /history:从会话 JSONL 末尾一页页往前读(每页按轮首对齐),凑够 turns 轮或读完为止。
    conversation.recent_messages = [registry](const std::string& id, std::size_t turns,
                                             std::string* error) -> std::optional<std::vector<ChatMessage>> {
        constexpr int kMaxPages = 5;
        auto entry = registry->acquire(id);
        if (!entry) {
            if (error) *error = "会话不在运行中";
            return std::nullopt;
        }
        const auto path = SessionStorage::session_path(SessionStorage::get_project_dir(entry->cwd), id);
        std::vector<ChatMessage> messages;
        try {
            SessionHistoryRequest request;
            for (int page = 0; page < kMaxPages; ++page) {
                auto result = load_session_history_page(path, request);
                std::vector<ChatMessage> chunk;
                chunk.reserve(result.messages.size());
                for (auto& row : result.messages) chunk.push_back(std::move(row.message));
                messages.insert(messages.begin(), std::make_move_iterator(chunk.begin()),
                                std::make_move_iterator(chunk.end()));
                const auto starts = std::count_if(messages.begin(), messages.end(), channels::core::starts_history_turn);
                if (static_cast<std::size_t>(starts) >= turns || !result.has_more) break;
                request.before = decode_history_cursor(result.before);
                if (!request.before) break;
            }
        } catch (const std::exception& e) {
            LOG_WARN("[channels] cannot read history of session " + id + ": " + e.what());
            if (error) *error = "读取会话记录失败";
            return std::nullopt;
        }
        return messages;
    };
    conversation.set_delegate = [registry](const std::string& id, const ChannelDelegate& delegate) {
        if (auto entry = registry->acquire(id); entry && entry->sm) entry->sm->set_channel_delegate(delegate);
    };
    // 图片消息:回复里的图用本机浏览器打开本 daemon 的渲染页截图;上限与浏览器取自 channel_images 配置。
    if (config && config_mu) {
        channels::core::FigureRendererOptions render_options;
        render_options.base_url = [config, config_mu] {
            std::shared_lock<std::shared_mutex> lock(*config_mu);
            const auto& bind = config->web.bind;
            const bool any = bind.empty() || bind == "0.0.0.0" || bind == "::" || bind == "localhost";
            return "http://" + (any ? std::string("127.0.0.1") : bind) + ":" + std::to_string(config->web.port);
        };
        render_options.browser_override = [config, config_mu] {
            std::shared_lock<std::shared_mutex> lock(*config_mu);
            return config->channel_images.browser;
        };
        render_options.work_dir = path_from_utf8(get_acecode_dir()) / "cache" / "figure-render";
        auto renderer = std::make_shared<channels::core::FigureRenderer>(std::move(render_options));
        conversation.images.render_figure = [renderer](const std::string& kind, const std::string& source) {
            return renderer->render(kind, source);
        };
        conversation.images.max_base64_bytes = [config, config_mu] {
            std::shared_lock<std::shared_mutex> lock(*config_mu);
            return config->channel_images.max_base64_bytes;
        };
    }
    services.broadcast = std::move(deps.broadcast);
    // /verbose 与设置页共用一条写入路径;写完推给开着的设置页。路径为空 = <data_dir>/config.json。
    if (config && config_mu) {
        conversation.verbose.get = [config] { return config->channels.verbose.load(); };
        conversation.verbose.reload = [config, config_mu] {
            std::lock_guard<std::shared_mutex> lock(*config_mu);
            reload_channels_config(*config);
            return config->channels.verbose.load();
        };
        conversation.verbose.set = [config, config_mu, broadcast = services.broadcast](bool verbose,
                                                                                     std::string* error) {
            {
                std::lock_guard<std::shared_mutex> lock(*config_mu);
                if (!save_channels_verbose(*config, verbose, {}, error)) return false;
            }
            if (broadcast) broadcast("channels_settings", {{"verbose", verbose}});
            return true;
        };
    }
    // 插件自带平台的连接程序交还插件选项:按平台找到插件,走与设置页同一个写入口。在连接程序的
    // 读线程上调用,所以只写选项;web 层的选项核对线程每秒看一次安装记录,发现变化就刷新运行时
    // (含消息通道对账:liveOptions 发 configure,其它选项重启连接程序)并广播。
    services.plugin_options = [](const std::string& platform, const nlohmann::json& options) {
        const auto* spec = channels::core::find_platform_spec(platform);
        if (!spec || !spec->plugin) return;
        std::string plugin;
        for (const auto& [key, value] : spec->plugin->env)
            if (key == "ACECODE_PLUGIN_NAME") plugin = value;
        if (plugin.empty()) return;
        const auto written = plugins::write_plugin_options(get_acecode_dir(), plugin, options);
        if (!written.ok) LOG_WARN("[channels/" + platform + "] plugin options rejected: " + written.error);
    };
    services.current_pid = [] { return static_cast<std::int64_t>(current_pid()); };
    services.endpoints = std::move(deps.endpoints);
    services.bind = std::move(deps.bind);
    services.weixin_login = std::move(deps.weixin_login);
    if (deps.tune_services) deps.tune_services(services);
    const auto root = deps.root.empty() ? im_channels_root() : deps.root;
    return std::make_unique<channels::core::ChannelHost>(root, std::move(services));
}

std::filesystem::path im_channel_plugins_root() { return path_from_utf8(get_acecode_dir()) / "connectors"; }

namespace {

std::string option_env_key(const std::string& key) {
    std::string out;
    for (const char c : key) {
        const auto u = static_cast<unsigned char>(c);
        out.push_back(std::isalnum(u) ? static_cast<char>(std::toupper(u)) : '_');
    }
    return out;
}

// 插件的目录、数据目录与选项变量(与插件钩子同一套)。清单 liveOptions 列出的选项不进参与比较的 env,
// 放进 live:改了不重启连接程序(openspec add-plugin-settings-actions D8)。
void attach_plugin_environment(channels::core::PlatformSpec& spec, const plugins::LoadedPlugin& plugin) {
    std::set<std::string> live_keys;
    for (const auto& option : spec.live_options) {
        // 敏感选项不当 live:改了照旧重启,新值经环境变量交给连接程序。
        const auto& declared = plugin.manifest.user_config;
        if (std::any_of(declared.begin(), declared.end(), [&option](const plugins::UserConfigOption& item) {
                return item.key == option && item.sensitive;
            }))
            continue;
        live_keys.insert("ACECODE_PLUGIN_OPTION_" + option_env_key(option));
        live_keys.insert("CLAUDE_PLUGIN_OPTION_" + option_env_key(option));
    }
    std::vector<std::pair<std::string, std::string>> live_env;
    for (const auto& [key, value] : plugins::plugin_hook_environment(plugin)) {
        if (live_keys.count(key)) {
            live_env.emplace_back(key, value);
        } else {
            spec.plugin->env.emplace_back(key, value);
        }
    }
    if (spec.live_options.empty()) return;
    nlohmann::json values = nlohmann::json::object();
    for (const auto& option : spec.live_options) {
        if (plugin.options.is_object() && plugin.options.contains(option)) values[option] = plugin.options[option];
    }
    spec.plugin->live = std::make_shared<channels::core::PluginLiveOptions>();
    spec.plugin->live->assign(std::move(live_env), std::move(values));
}

} // namespace

channels::core::PluginScanResult collect_im_channel_platforms(const std::filesystem::path& connectors_root) {
    channels::core::PluginScanResult result;
    // 全局层:消息通道属于整个 daemon,不随某个会话的工作区变化。
    if (const auto catalog = plugins::process_plugin_catalog()) {
        for (const auto& plugin : catalog->plugins) {
            for (const auto& channel : plugin.components.channels) {
                std::string error;
                auto spec = channels::core::load_plugin_manifest_file(channel.manifest, &error);
                if (!spec) {
                    result.errors.push_back(path_to_utf8(channel.manifest) + ": " + error);
                    continue;
                }
                attach_plugin_environment(*spec, plugin);
                // 用户在插件详情里改了显示名称 / 卡片说明:卡片跟着变(选项变化本来就会重读清单)。
                channels::core::apply_plugin_display_options(*spec, plugin.options);
                channels::core::PluginScanResult one;
                one.platforms.push_back(std::move(*spec));
                channels::core::merge_plugin_platforms(result, std::move(one));
            }
        }
    }
    auto connectors = channels::core::scan_plugin_platforms(connectors_root);
    // 连接器目录里与插件同名的清单:插件的生效,不算问题,也不写日志。
    connectors.platforms.erase(
        std::remove_if(connectors.platforms.begin(), connectors.platforms.end(),
                       [&result](const channels::core::PlatformSpec& spec) {
                           return std::any_of(result.platforms.begin(), result.platforms.end(),
                                              [&spec](const channels::core::PlatformSpec& taken) {
                                                  return taken.name == spec.name;
                                              });
                       }),
        connectors.platforms.end());
    channels::core::merge_plugin_platforms(result, std::move(connectors));
    return result;
}

std::vector<std::string> register_im_channel_plugins(const std::filesystem::path& connectors_root) {
    auto scanned = collect_im_channel_platforms(connectors_root);
    for (const auto& error : scanned.errors) LOG_WARN("[channels] plugin manifest skipped: " + error);
    const auto names = channels::core::register_plugin_platforms(std::move(scanned.platforms));
    for (const auto& name : names) LOG_INFO("[channels] plugin platform registered: " + name);
    return names;
}

ImChannelPlatformSync::ImChannelPlatformSync(channels::core::ChannelHost& host,
                                             std::filesystem::path connectors_root,
                                             std::chrono::milliseconds interval)
    : host_(host), connectors_root_(std::move(connectors_root)), interval_(interval) {}

ImChannelPlatformSync::~ImChannelPlatformSync() { stop(); }

void ImChannelPlatformSync::start() {
    {
        std::lock_guard<std::mutex> lock(wake_mu_);
        stopping_ = false;
    }
    if (!thread_.joinable()) thread_ = acecode::JoiningThread(&ImChannelPlatformSync::loop, this);
}

void ImChannelPlatformSync::stop() {
    {
        std::lock_guard<std::mutex> lock(wake_mu_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    // 等正在进行的那次对账结束;之后的 sync_now 看到 stopping_ 直接返回。
    std::lock_guard<std::mutex> sync(sync_mu_);
}

void ImChannelPlatformSync::sync_now() {
    std::lock_guard<std::mutex> sync(sync_mu_);
    {
        std::lock_guard<std::mutex> lock(wake_mu_);
        if (stopping_) return;
    }
    auto scanned = collect_im_channel_platforms(connectors_root_);
    if (scanned.errors != logged_errors_) {
        for (const auto& error : scanned.errors) LOG_WARN("[channels] plugin manifest skipped: " + error);
        logged_errors_ = scanned.errors;
    }
    channels::core::register_plugin_platforms(std::move(scanned.platforms));
    host_.sync_platforms();
    host_.sync_commands();
    // liveOptions 的值变了而连接程序没重启:经 configure 的 options 告诉正在运行的连接程序。
    for (const auto& spec : channels::core::platform_specs()) {
        if (!spec.plugin || !spec.plugin->live) continue;
        const auto revision = spec.plugin->live->revision();
        const auto found = live_revisions_.find(spec.name);
        const bool changed = found != live_revisions_.end() && found->second != revision;
        live_revisions_[spec.name] = revision;
        if (!changed || !host_.has_platform(spec.name)) continue;
        try {
            host_.platform(spec.name).action("configure_options", spec.plugin->live->options());
        } catch (const std::exception& e) {
            LOG_INFO("[channels/" + spec.name + "] live options not delivered: " + std::string(e.what()));
        }
    }
}

void ImChannelPlatformSync::loop() {
    while (true) {
        {
            // 提前醒来只是早一点对账,不用判断条件。
            std::unique_lock<std::mutex> lock(wake_mu_);
            if (stopping_) return;
            wake_.wait_for(lock, interval_);
            if (stopping_) return;
        }
        try {
            sync_now();
        } catch (const std::exception& e) {
            LOG_WARN(std::string("[channels] platform sync failed: ") + e.what());
        }
    }
}

} // namespace acecode::daemon
