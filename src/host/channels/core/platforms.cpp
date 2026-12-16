#include "channels/core/platforms.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <shared_mutex>

namespace acecode::channels::core {
namespace {

std::vector<PlatformSpec> build_specs() {
    std::vector<PlatformSpec> specs;

    PlatformSpec qq;
    qq.name = "qq";
    qq.label = "QQ";
    qq.fields = {{"app_id"}, {"app_secret", true}};
    qq.account_field = "app_id";
    qq.group_scoped_members = true;          // 群成员 openid 按群隔离
    qq.principals_scoped_to_account = true;  // 用户 openid 按机器人隔离
    qq.owner_binding = OwnerBinding::Scan;
    qq.scan_bind = true;
    specs.push_back(qq);

    // 微信(iLink 机器人):凭据全部来自扫码登录,设置页不能手填。
    PlatformSpec weixin;
    weixin.name = "weixin";
    weixin.label = "微信";
    weixin.fields = {{"bot_token", true, true, false},
                     {"bot_id", false, true, false},
                     {"base_url", false, false, false}};
    weixin.account_field = "bot_id";
    weixin.principals_scoped_to_account = true;
    weixin.owner_binding = OwnerBinding::Scan;
    weixin.scan_bind = true;
    specs.push_back(weixin);

    PlatformSpec feishu;
    feishu.name = "feishu";
    feishu.label = "飞书";
    feishu.fields = {{"app_id"}, {"app_secret", true}, {"domain", false, false}};
    feishu.account_field = "app_id";
    feishu.principals_scoped_to_account = true;  // open_id 按应用隔离
    specs.push_back(feishu);

    PlatformSpec dingtalk;
    dingtalk.name = "dingtalk";
    dingtalk.label = "钉钉";
    dingtalk.fields = {{"client_id"}, {"client_secret", true}, {"robot_code", false, false}};
    dingtalk.account_field = "client_id";
    dingtalk.principals_scoped_to_account = true;
    specs.push_back(dingtalk);

    PlatformSpec telegram;
    telegram.name = "telegram";
    telegram.label = "Telegram";
    telegram.fields = {{"token", true}};
    telegram.owner_binding = OwnerBinding::Link;  // 账号 id 是 token 冒号前一段
    specs.push_back(telegram);

    PlatformSpec discord;
    discord.name = "discord";
    discord.label = "Discord";
    // bot_id 与 application_id 由校验得出;设置页用 application_id 拼邀请链接。
    discord.fields = {{"token", true}, {"bot_id", false, false, false}, {"application_id", false, false, false}};
    discord.account_field = "bot_id";  // 用户 id 全局唯一,换机器人不清名单
    specs.push_back(discord);

    PlatformSpec line;
    line.name = "line";
    line.label = "LINE";
    // Channel ID + Channel secret 换短期令牌;长期令牌是可选的替代。public_url 为空时自动起
    // Cloudflare 临时隧道。
    line.fields = {{"channel_id"},
                   {"channel_secret", true},
                   {"access_token", true, false},
                   {"bot_id", false, false, false},
                   {"public_url", false, false}};
    line.account_field = "bot_id";
    line.principals_scoped_to_account = true;  // userId 按 Provider 隔离
    specs.push_back(line);

    return specs;
}

const std::vector<PlatformSpec>& builtin_specs() {
    static const std::vector<PlatformSpec> specs = build_specs();
    return specs;
}

// 插件平台表。运行期可以整份替换(装 / 卸插件、连接器目录变化),读者在各个线程上。
// mu 是叶子锁:持有时不调用表以外的任何东西。
// 交出去的 PlatformSpec 指针不能失效,所以被替换下来的对象挪进 retired,不销毁。
struct PluginRegistry {
    std::shared_mutex mu;
    std::vector<std::shared_ptr<const PlatformSpec>> live;
    std::vector<std::shared_ptr<const PlatformSpec>> retired;
};

PluginRegistry& plugin_registry() {
    static PluginRegistry registry;
    return registry;
}

bool same_plugin_platform(const PlatformSpec& a, const PlatformSpec& b) {
    if (a.name != b.name || a.label != b.label || a.watched_groups != b.watched_groups ||
        a.description != b.description || a.live_options != b.live_options)
        return false;
    if (!a.plugin || !b.plugin) return !a.plugin && !b.plugin;
    return a.plugin->manifest_dir == b.plugin->manifest_dir && a.plugin->command == b.plugin->command &&
           a.plugin->args == b.plugin->args && a.plugin->env == b.plugin->env;
}

} // namespace

std::vector<PlatformSpec> platform_specs() {
    auto specs = builtin_specs();
    auto& registry = plugin_registry();
    std::shared_lock<std::shared_mutex> lock(registry.mu);
    for (const auto& plugin : registry.live) specs.push_back(*plugin);
    return specs;
}

bool valid_platform_name(const std::string& name) {
    if (name.size() < 2 || name.size() > 32 || name[0] < 'a' || name[0] > 'z') return false;
    for (const char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

bool is_builtin_platform(const std::string& name) {
    for (const auto& spec : builtin_specs())
        if (spec.name == name) return true;
    return false;
}

std::vector<std::string> register_plugin_platforms(std::vector<PlatformSpec> plugins) {
    std::vector<std::string> names;
    auto& registry = plugin_registry();
    std::unique_lock<std::shared_mutex> lock(registry.mu);
    std::vector<std::shared_ptr<const PlatformSpec>> next;
    for (auto& plugin : plugins) {
        if (!plugin.plugin || !valid_platform_name(plugin.name) || is_builtin_platform(plugin.name)) continue;
        if (std::find(names.begin(), names.end(), plugin.name) != names.end()) continue;
        names.push_back(plugin.name);
        const auto same = std::find_if(registry.live.begin(), registry.live.end(),
                                       [&plugin](const std::shared_ptr<const PlatformSpec>& current) {
                                           return same_plugin_platform(*current, plugin);
                                       });
        if (same != registry.live.end()) {
            // 只有 liveOptions 的值变了:沿用原对象(连接程序不重启),值换成新的。
            const auto& kept = (*same)->plugin;
            if (kept->live && plugin.plugin->live) kept->live->assign(plugin.plugin->live->env(), plugin.plugin->live->options());
            next.push_back(*same);
        } else {
            next.push_back(std::make_shared<const PlatformSpec>(std::move(plugin)));
        }
    }
    for (auto& previous : registry.live) {
        if (std::find(next.begin(), next.end(), previous) == next.end()) registry.retired.push_back(std::move(previous));
    }
    registry.live = std::move(next);
    return names;
}

namespace {

std::vector<PlatformSpec> registered_plugin_copies() {
    auto& registry = plugin_registry();
    std::shared_lock<std::shared_mutex> lock(registry.mu);
    std::vector<PlatformSpec> copies;
    for (const auto& plugin : registry.live) copies.push_back(*plugin);
    return copies;
}

} // namespace

ScopedPluginPlatforms::ScopedPluginPlatforms(std::vector<PlatformSpec> plugins)
    : previous_(registered_plugin_copies()) {
    register_plugin_platforms(std::move(plugins));
}

ScopedPluginPlatforms::~ScopedPluginPlatforms() { register_plugin_platforms(std::move(previous_)); }

const PlatformSpec* find_platform_spec(const std::string& name) {
    for (const auto& spec : builtin_specs())
        if (spec.name == name) return &spec;
    auto& registry = plugin_registry();
    std::shared_lock<std::shared_mutex> lock(registry.mu);
    for (const auto& plugin : registry.live)
        if (plugin->name == name) return plugin.get();
    return nullptr;
}

std::vector<std::string> platform_names() {
    std::vector<std::string> names;
    for (const auto& spec : builtin_specs()) names.push_back(spec.name);
    auto& registry = plugin_registry();
    std::shared_lock<std::shared_mutex> lock(registry.mu);
    for (const auto& plugin : registry.live) names.push_back(plugin->name);
    return names;
}

std::string platform_label(const std::string& name) {
    const auto* spec = find_platform_spec(name);
    return spec ? spec->label : name;
}

bool credentials_complete(const PlatformSpec& spec, const nlohmann::json& credentials) {
    if (!credentials.is_object()) return false;
    for (const auto& field : spec.fields) {
        if (!field.required) continue;
        const auto it = credentials.find(field.key);
        if (it == credentials.end() || !it->is_string() || it->get<std::string>().empty()) return false;
    }
    return true;
}

std::string account_of(const PlatformSpec& spec, const nlohmann::json& credentials) {
    if (!credentials.is_object()) return {};
    if (!spec.account_field.empty()) return credentials.value(spec.account_field, std::string{});
    const auto token = credentials.value("token", std::string{});
    const auto colon = token.find(':');
    return colon == std::string::npos ? std::string{} : token.substr(0, colon);
}

} // namespace acecode::channels::core
