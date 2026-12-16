#include "plugin_platforms.hpp"

#include "utils/utf8_path.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace acecode::channels::core {
namespace {

constexpr std::uintmax_t kMaxManifestBytes = 64 * 1024;
constexpr std::size_t kMaxLabelBytes = 64;
constexpr std::size_t kMaxDescriptionBytes = 300;
constexpr std::size_t kMaxArgs = 32;
constexpr std::size_t kMaxArgBytes = 4096;
constexpr const char* kManifestDirToken = "${manifest_dir}";

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

// 选项名:清单里的可选字符串字段;类型不对时报错。
bool option_field(const nlohmann::json& manifest, const char* key, std::string& out, std::string* error) {
    const auto it = manifest.find(key);
    if (it == manifest.end()) return true;
    if (!it->is_string() || it->get<std::string>().size() > 128)
        return fail(error, std::string(key) + " 必须是插件选项名(字符串)");
    out = it->get<std::string>();
    return true;
}

std::string trimmed(const std::string& text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return {};
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

std::string replace_all(std::string text, const std::string& from, const std::string& to) {
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
        text.replace(at, from.size(), to);
    return text;
}

} // namespace

std::optional<PlatformSpec> parse_plugin_manifest(const nlohmann::json& manifest,
                                                  const std::filesystem::path& manifest_dir, std::string* error) {
    const auto reject = [error](const std::string& message) {
        fail(error, message);
        return std::optional<PlatformSpec>{};
    };
    if (!manifest.is_object()) return reject("清单不是 JSON 对象");
    if (manifest.value("schema", std::string{}) != kPluginManifestSchema)
        return reject(std::string("schema 必须是 ") + kPluginManifestSchema);

    const auto name_it = manifest.find("name");
    if (name_it == manifest.end() || !name_it->is_string() || !valid_platform_name(name_it->get<std::string>()))
        return reject("name 只能由小写字母、数字和连字符组成,以字母开头,2-32 个字符");
    const auto name = name_it->get<std::string>();
    if (is_builtin_platform(name)) return reject("name 与内置平台重名:" + name);

    const auto label_it = manifest.find("label");
    if (label_it == manifest.end() || !label_it->is_string() || label_it->get<std::string>().empty() ||
        label_it->get<std::string>().size() > kMaxLabelBytes)
        return reject("label 必须是 1-64 字节的字符串");

    const auto account = manifest.value("account", std::string{});
    if (account != "self") return reject("account 目前只支持 self");

    std::error_code ec;
    const auto dir = std::filesystem::absolute(manifest_dir, ec).lexically_normal();
    if (ec) return reject("无法解析清单目录");
    const auto dir_utf8 = path_to_utf8(dir);

    auto command_it = manifest.find("command");
    if (command_it == manifest.end() || !command_it->is_string() || command_it->get<std::string>().empty())
        return reject("缺少 command");
#ifdef _WIN32
    // 一份清单要在 Windows 与其它系统上都能用时,Windows 的启动程序写在 commandWindows
    // (与插件钩子的同名字段一个意思:无扩展名的脚本在 Windows 上起不来)。
    if (const auto windows_it = manifest.find("commandWindows");
        windows_it != manifest.end() && windows_it->is_string() && !windows_it->get<std::string>().empty())
        command_it = windows_it;
#endif
    auto command = path_from_utf8(command_it->get<std::string>());
    if (command.is_relative()) command = dir / command;
    command = command.lexically_normal();
    if (!std::filesystem::is_regular_file(command, ec)) return reject("command 指向的程序不存在");

    PluginLaunch launch;
    launch.manifest_dir = dir_utf8;
    launch.command = path_to_utf8(command);
    if (const auto args_it = manifest.find("args"); args_it != manifest.end()) {
        if (!args_it->is_array() || args_it->size() > kMaxArgs) return reject("args 必须是最多 32 项的字符串数组");
        for (const auto& arg : *args_it) {
            if (!arg.is_string() || arg.get<std::string>().size() > kMaxArgBytes)
                return reject("args 必须是最多 32 项的字符串数组");
            launch.args.push_back(replace_all(arg.get<std::string>(), kManifestDirToken, dir_utf8));
        }
    }

    PlatformSpec spec;
    if (const auto it = manifest.find("description"); it != manifest.end()) {
        if (!it->is_string() || it->get<std::string>().size() > kMaxDescriptionBytes)
            return reject("description 必须是最多 300 字节的字符串");
        spec.description = trimmed(it->get<std::string>());
    }
    std::string option_error;
    if (!option_field(manifest, "labelOption", spec.label_option, &option_error) ||
        !option_field(manifest, "descriptionOption", spec.description_option, &option_error))
        return reject(option_error);
    if (const auto it = manifest.find("liveOptions"); it != manifest.end()) {
        if (!it->is_array() || it->size() > 32) return reject("liveOptions 必须是最多 32 个插件选项名的数组");
        for (const auto& key : *it) {
            if (!key.is_string() || key.get<std::string>().empty() || key.get<std::string>().size() > 128)
                return reject("liveOptions 必须是最多 32 个插件选项名的数组");
            spec.live_options.push_back(key.get<std::string>());
        }
    }
    spec.name = name;
    spec.label = label_it->get<std::string>();
    spec.owner_binding = OwnerBinding::Self;
    spec.plugin = std::move(launch);
    if (const auto features = manifest.find("features"); features != manifest.end() && features->is_array()) {
        for (const auto& feature : *features)
            if (feature.is_string() && feature.get<std::string>() == "watched_groups") spec.watched_groups = true;
    }
    return spec;
}

std::optional<PlatformSpec> load_plugin_manifest_file(const std::filesystem::path& manifest_path,
                                                      std::string* error) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(manifest_path, ec);
    if (ec || size > kMaxManifestBytes) {
        fail(error, "清单不可读或超过 64 KiB");
        return std::nullopt;
    }
    std::ifstream in(manifest_path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto json = nlohmann::json::parse(text, nullptr, false);
    if (json.is_discarded()) {
        fail(error, "不是合法的 JSON");
        return std::nullopt;
    }
    return parse_plugin_manifest(json, manifest_path.parent_path(), error);
}

void apply_plugin_display_options(PlatformSpec& spec, const nlohmann::json& options) {
    if (!options.is_object()) return;
    const auto value_of = [&options](const std::string& key) {
        if (key.empty()) return std::string{};
        const auto it = options.find(key);
        return it != options.end() && it->is_string() ? trimmed(it->get<std::string>()) : std::string{};
    };
    if (const auto label = value_of(spec.label_option); !label.empty() && label.size() <= kMaxLabelBytes)
        spec.label = label;
    if (const auto description = value_of(spec.description_option);
        !description.empty() && description.size() <= kMaxDescriptionBytes)
        spec.description = description;
}

void merge_plugin_platforms(PluginScanResult& base, PluginScanResult extra) {
    for (auto& error : extra.errors) base.errors.push_back(std::move(error));
    for (auto& spec : extra.platforms) {
        const bool duplicate = std::any_of(base.platforms.begin(), base.platforms.end(),
                                           [&spec](const PlatformSpec& other) { return other.name == spec.name; });
        if (duplicate) {
            const auto where = spec.plugin ? spec.plugin->manifest_dir : std::string{};
            base.errors.push_back(where + ": 与已注册的插件重名:" + spec.name);
            continue;
        }
        base.platforms.push_back(std::move(spec));
    }
}

PluginScanResult scan_plugin_platforms(const std::filesystem::path& connectors_root) {
    PluginScanResult result;
    std::error_code ec;
    if (!std::filesystem::is_directory(connectors_root, ec)) return result;
    std::vector<std::filesystem::path> dirs;
    for (const auto& entry : std::filesystem::directory_iterator(connectors_root, ec)) {
        std::error_code entry_ec;
        if (entry.is_directory(entry_ec)) dirs.push_back(entry.path());
    }
    std::sort(dirs.begin(), dirs.end());
    for (const auto& dir : dirs) {
        const auto path = dir / kPluginManifestFile;
        std::error_code file_ec;
        if (!std::filesystem::is_regular_file(path, file_ec)) continue;
        std::string error;
        auto spec = load_plugin_manifest_file(path, &error);
        if (!spec) {
            result.errors.push_back(path_to_utf8(path) + ": " + error);
            continue;
        }
        PluginScanResult one;
        one.platforms.push_back(std::move(*spec));
        merge_plugin_platforms(result, std::move(one));
    }
    return result;
}

} // namespace acecode::channels::core
