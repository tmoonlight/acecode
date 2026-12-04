#include "plugins_cli.hpp"

#include "plugin_install/claude_import.hpp"
#include "plugin_install/plugin_install.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_report.hpp"
#include "plugins/plugin_settings.hpp"
#include "plugins/plugin_store.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <ostream>

namespace acecode::plugins_cli {

using nlohmann::json;

namespace {

constexpr int kUsageError = 64;

struct Parsed {
    std::string command;
    std::vector<std::string> positional;
    bool json_output = false;
    bool trust_hooks = false;
    bool disabled = false;
    bool purge = false;
    bool list = false;
    std::string sha256;
    std::string scope = "user";
    std::string error;
};

Parsed parse(const std::vector<std::string>& args) {
    Parsed p;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--json") p.json_output = true;
        else if (a == "--trust-hooks") p.trust_hooks = true;
        else if (a == "--disabled") p.disabled = true;
        else if (a == "--purge") p.purge = true;
        else if (a == "--list") p.list = true;
        else if (a == "--sha256") {
            if (i + 1 >= args.size()) p.error = "--sha256 requires a value";
            else p.sha256 = args[++i];
        } else if (a == "--scope" || a == "-s") {
            if (i + 1 >= args.size()) p.error = "--scope requires user, project or local";
            else p.scope = args[++i];
        } else if (a.rfind("--scope=", 0) == 0) {
            p.scope = a.substr(8);
        } else if (!a.empty() && a.front() == '-' && a != "-h" && a != "--help") {
            p.error = "unknown option: " + a;
        } else if (p.command.empty()) {
            p.command = a;
        } else {
            p.positional.push_back(a);
        }
    }
    if (p.command == "-h" || p.command == "--help") p.command = "help";
    return p;
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::optional<json> parse_option_value(const plugins::UserConfigOption& option,
                                       const std::string& raw) {
    if (option.type == "boolean") {
        const std::string v = lower(raw);
        if (v == "true" || v == "on" || v == "1" || v == "yes") return json(true);
        if (v == "false" || v == "off" || v == "0" || v == "no") return json(false);
        return std::nullopt;
    }
    if (option.type == "number") {
        try {
            std::size_t used = 0;
            const double number = std::stod(raw, &used);
            if (used != raw.size()) return std::nullopt;
            return json(number);
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    if (option.multiple) {
        json list = json::array();
        std::size_t start = 0;
        while (start <= raw.size()) {
            const auto comma = raw.find(',', start);
            const std::string item = raw.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
            if (!item.empty()) list.push_back(item);
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
        return list;
    }
    return json(raw);
}

void print_hook_note(const json& report, bool trusted, std::ostream& out) {
    if (!report.contains("hooks") || report["hooks"].value("handlers", 0) == 0) return;
    if (trusted) {
        out << "Hook commands were trusted.\n";
    } else {
        out << "Hook commands stay pending until you review them: acecode plugin trust "
            << report.value("name", std::string{}) << " (or Settings > Hooks)\n";
    }
}

int trust_hooks(const std::string& data_dir, const std::string& name, std::ostream& out, std::ostream& error) {
    plugins::ScopedProcessPluginCatalog scope({data_dir, {}, std::nullopt});
    std::string trust_error;
    const int trusted = plugins::trust_installed_plugin_hooks(name, &trust_error);
    if (trusted < 0) {
        error << "acecode plugin: cannot save hook trust: " << trust_error << "\n";
        return 1;
    }
    out << "Trusted " << trusted << " hook command(s) of " << name << ".\n";
    return 0;
}

int report_install(const plugins::InstallOutcome& outcome,
                   const Parsed& p,
                   const std::string& data_dir,
                   std::ostream& out,
                   std::ostream& error) {
    if (!outcome.ok) {
        error << "acecode plugin: " << outcome.error << "\n";
        return 1;
    }
    if (p.json_output) {
        out << json{{"plugin", outcome.report}, {"updated", outcome.updated}}.dump(2) << "\n";
    } else {
        out << (outcome.updated ? "Updated " : "Installed ") << outcome.record.name << " "
            << outcome.record.version << "\n" << plugins::format_plugin_report_text(outcome.report);
    }
    if (p.trust_hooks) return trust_hooks(data_dir, outcome.record.name, out, error);
    if (!p.json_output) print_hook_note(outcome.report, false, out);
    return 0;
}

} // namespace

std::string command_help() {
    return
        "Usage: acecode plugin <command>\n"
        "\n"
        "  list                              List installed plugins\n"
        "  show <name>                       Show a plugin's components and compatibility\n"
        "  validate <folder|zip>             Check a plugin without installing it\n"
        "  add <folder|zip> [--sha256 <hex>] [--trust-hooks] [--disabled]\n"
        "                                    Install or update a plugin\n"
        "  remove <name> [--purge]           Uninstall (--purge also deletes its data)\n"
        "  enable <name> | disable <name> [--scope user|project|local]\n"
        "                                    Turn a plugin on or off; project writes\n"
        "                                    .acecode/settings.json, local writes\n"
        "                                    .acecode/settings.local.json of this workspace\n"
        "  reset <name> --scope project|local Drop this workspace's override\n"
        "  set <name> <key>=<value>...       Change plugin options\n"
        "  trust <name>                      Trust the plugin's current hook commands\n"
        "  import claude [--list] [<id>...] [--trust-hooks]\n"
        "                                    Copy plugins installed in Claude Code\n"
        "\n"
        "Add --json for machine-readable output. Developer loop:\n"
        "  acecode plugin validate ./my-plugin\n"
        "  acecode -p --plugin-dir ./my-plugin --enable-skills my-plugin:review \"try it\"\n";
}

int run_cli(const std::vector<std::string>& arguments,
            std::ostream& out,
            std::ostream& error,
            const std::string& data_dir_override) {
    const Parsed p = parse(arguments);
    if (!p.error.empty()) {
        error << "acecode plugin: " << p.error << "\n" << command_help();
        return kUsageError;
    }
    const std::string data_dir = data_dir_override.empty() ? get_acecode_dir() : data_dir_override;
    const std::string cwd = current_path_utf8();
    const auto scope = plugins::parse_plugin_scope(p.scope);
    if (!scope) {
        error << "acecode plugin: --scope must be user, project or local\n";
        return kUsageError;
    }
    const auto need = [&p, &error](std::size_t count) {
        if (p.positional.size() >= count) return true;
        error << "acecode plugin " << p.command << ": missing argument\n" << command_help();
        return false;
    };

    if (p.command.empty() || p.command == "help") {
        out << command_help();
        return p.command.empty() ? kUsageError : 0;
    }
    if (p.command == "list") {
        const json reports = plugins::list_installed_plugin_reports(data_dir, cwd);
        out << (p.json_output ? json{{"plugins", reports}}.dump(2) + "\n"
                              : plugins::format_plugin_list_text(reports));
        return 0;
    }
    if (p.command == "show") {
        if (!need(1)) return kUsageError;
        auto report = plugins::installed_plugin_report(data_dir, p.positional[0], cwd);
        if (!report) {
            error << "acecode plugin: plugin is not installed: " << p.positional[0] << "\n";
            return 1;
        }
        out << (p.json_output ? report->dump(2) + "\n" : plugins::format_plugin_report_text(*report));
        return 0;
    }
    if (p.command == "validate") {
        if (!need(1)) return kUsageError;
        const auto outcome = plugins::inspect_plugin_source(data_dir, path_from_utf8(p.positional[0]));
        if (p.json_output) {
            out << json{{"ok", outcome.ok}, {"error", outcome.error}, {"plugin", outcome.report},
                        {"diagnostics", outcome.diagnostics}}.dump(2) << "\n";
        } else if (outcome.ok) {
            out << plugins::format_plugin_report_text(outcome.report);
            for (const auto& d : outcome.diagnostics) {
                if (d.value("severity", std::string{}) == "warning") {
                    out << "  warning: " << d.value("message", std::string{}) << "\n";
                }
            }
        } else {
            error << "acecode plugin: " << outcome.error << "\n";
        }
        return outcome.ok ? 0 : 1;
    }
    if (p.command == "add" || p.command == "install") {
        if (!need(1)) return kUsageError;
        plugins::InstallRequest request;
        if (p.disabled) request.enabled = false;
        return report_install(plugins::install_plugin_from_path(
            data_dir, path_from_utf8(p.positional[0]), request, p.sha256), p, data_dir, out, error);
    }
    if (p.command == "remove" || p.command == "uninstall") {
        if (!need(1)) return kUsageError;
        std::string message;
        if (!plugins::uninstall_plugin(data_dir, p.positional[0], p.purge, &message)) {
            error << "acecode plugin: " << message << "\n";
            return 1;
        }
        out << "Removed " << p.positional[0] << ".\n";
        return 0;
    }
    if (p.command == "enable" || p.command == "disable" || p.command == "reset") {
        if (!need(1)) return kUsageError;
        const std::string& name = p.positional[0];
        if (!plugins::find_installed_plugin(data_dir, name)) {
            error << "acecode plugin: plugin is not installed: " << name << "\n";
            return 1;
        }
        std::string message;
        bool ok = false;
        if (*scope == plugins::PluginScope::User) {
            if (p.command == "reset") {
                error << "acecode plugin reset: needs --scope project or --scope local\n";
                return kUsageError;
            }
            ok = plugins::set_plugin_enabled(data_dir, name, p.command == "enable", &message);
        } else {
            const std::optional<bool> value = p.command == "reset" ? std::nullopt
                : std::optional<bool>(p.command == "enable");
            ok = plugins::write_workspace_plugin_setting(cwd, data_dir, *scope, name, value, &message);
        }
        if (!ok) {
            error << "acecode plugin: " << message << "\n";
            return 1;
        }
        const char* verb = p.command == "enable" ? "Enabled " : p.command == "disable" ? "Disabled " : "Reset ";
        out << verb << name << " (" << plugins::to_string(*scope) << ").\n";
        return 0;
    }
    if (p.command == "set") {
        if (!need(2)) return kUsageError;
        const auto record = plugins::find_installed_plugin(data_dir, p.positional[0]);
        if (!record) {
            error << "acecode plugin: plugin is not installed: " << p.positional[0] << "\n";
            return 1;
        }
        auto plugin = plugins::load_plugin_at(data_dir, path_from_utf8(record->install_path), &*record);
        if (!plugin) {
            error << "acecode plugin: plugin files cannot be read\n";
            return 1;
        }
        json values = json::object();
        for (std::size_t i = 1; i < p.positional.size(); ++i) {
            const auto& pair = p.positional[i];
            const auto eq = pair.find('=');
            const std::string key = pair.substr(0, eq);
            const auto option = std::find_if(plugin->manifest.user_config.begin(), plugin->manifest.user_config.end(),
                                             [&key](const plugins::UserConfigOption& o) { return o.key == key; });
            if (eq == std::string::npos || option == plugin->manifest.user_config.end()) {
                error << "acecode plugin: unknown option or missing value: " << pair << "\n";
                return kUsageError;
            }
            auto value = parse_option_value(*option, pair.substr(eq + 1));
            if (!value) {
                error << "acecode plugin: invalid value for " << key << "\n";
                return kUsageError;
            }
            values[key] = *value;
        }
        std::string message;
        auto validated = plugins::validate_plugin_option_values(plugin->manifest, values, &message);
        if (!validated) {
            error << "acecode plugin: " << message << "\n";
            return kUsageError;
        }
        json merged = record->options.is_object() ? record->options : json::object();
        for (auto it = validated->begin(); it != validated->end(); ++it) merged[it.key()] = it.value();
        if (!plugins::set_plugin_options(data_dir, record->name, merged, &message)) {
            error << "acecode plugin: " << message << "\n";
            return 1;
        }
        out << "Updated options of " << record->name << ".\n";
        return 0;
    }
    if (p.command == "trust") {
        if (!need(1)) return kUsageError;
        return trust_hooks(data_dir, p.positional[0], out, error);
    }
    if (p.command == "import") {
        if (!need(1)) return kUsageError;
        if (p.positional[0] != "claude") {
            error << "acecode plugin import: only \"claude\" is supported\n";
            return kUsageError;
        }
        if (p.list || p.positional.size() == 1) {
            const auto candidates = plugins::list_claude_plugins(data_dir);
            if (p.json_output) {
                json items = json::array();
                for (const auto& c : candidates) items.push_back(plugins::claude_candidate_to_json(c));
                out << json{{"plugins", items}}.dump(2) << "\n";
                return 0;
            }
            if (candidates.empty()) out << "No plugins installed in Claude Code.\n";
            for (const auto& c : candidates) {
                out << "  " << c.id << " " << c.version << (c.exists ? "" : "  (folder missing)")
                    << (c.imported ? "  (already in ACECode)" : "") << "\n";
            }
            if (!candidates.empty()) out << "Import with: acecode plugin import claude <id>...\n";
            return 0;
        }
        int status = 0;
        for (std::size_t i = 1; i < p.positional.size(); ++i) {
            const int result = report_install(
                plugins::import_claude_plugin(data_dir, p.positional[i]), p, data_dir, out, error);
            if (result != 0) status = result;
        }
        return status;
    }
    error << "acecode plugin: unknown command: " << p.command << "\n" << command_help();
    return kUsageError;
}

} // namespace acecode::plugins_cli
