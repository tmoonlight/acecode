#include "im_channels.hpp"

#include "channels/core/figure_renderer.hpp"
#include "channels/core/history_text.hpp"
#include "channels/core/plugin_platforms.hpp"
#include "config/config.hpp"
#include "plugins/plugin_catalog.hpp"
#include "platform/process/os_process.hpp"
#include "utils/logger.hpp"
#include "remote_control/channel_session_events.hpp"
#include "session/session_history_page.hpp"
#include "session/session_storage.hpp"
#include "session_host/session_registry.hpp"
#include "skills/opencode_command.hpp"
#include "skills/skill_command_expander.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"
#include "web/handlers/models_handler.hpp"
#include "web/handlers/opencode_command_expander.hpp"
#include "web/session_reference_context.hpp"
#include "workspace/workspace_registry.hpp"

#include <algorithm>
#include <iterator>
#include <mutex>
#include <set>
#include <shared_mutex>

namespace acecode::daemon {

std::filesystem::path im_channels_root() { return path_from_utf8(get_acecode_dir()) / "channels"; }

std::unique_ptr<channels::core::ChannelHost> make_im_channel_host(ImChannelDeps deps) {
    channels::core::HostServices services;
    auto& conversation = services.conversation;
    auto* registry = deps.registry;
    auto* client = deps.client;
    const auto* config = deps.config;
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
        // 项目命令与技能一样以 /名称 调用(Desktop 下拉里也列在一起)。
        if (auto entry = registry->acquire(id); entry && !entry->no_workspace && !entry->cwd.empty()) {
            AppConfig snapshot;
            {
                std::shared_lock<std::shared_mutex> lock(*config_mu);
                snapshot = *config;
            }
            for (const auto& command : load_opencode_commands(snapshot, entry->cwd))
                if (!is_web_reserved_builtin_command(command.name) && seen.insert(command.name).second)
                    listing.push_back({command.name, command.description});
        }
        return listing;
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
    services.current_pid = [] { return static_cast<std::int64_t>(current_pid()); };
    services.endpoints = std::move(deps.endpoints);
    services.bind = std::move(deps.bind);
    services.weixin_login = std::move(deps.weixin_login);
    if (deps.tune_services) deps.tune_services(services);
    const auto root = deps.root.empty() ? im_channels_root() : deps.root;
    return std::make_unique<channels::core::ChannelHost>(root, std::move(services));
}

std::filesystem::path im_channel_plugins_root() { return path_from_utf8(get_acecode_dir()) / "connectors"; }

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
                for (const auto& [key, value] : plugins::plugin_hook_environment(plugin))
                    spec->plugin->env.emplace_back(key, value);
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
