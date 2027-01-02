#include "configure_catalog.hpp"
#include "provider/models_dev_catalog_cache.hpp"

#include "configure_picker.hpp"
#include "config/builtin_model_catalog.hpp"
#include "utils/encoding.hpp"
#include "platform/terminal/terminal_input.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <sstream>

namespace acecode {

namespace {

std::string lower(std::string v) {
    std::transform(v.begin(), v.end(), v.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return v;
}

bool contains_ci(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return lower(haystack).find(lower(needle)) != std::string::npos;
}

std::string env_get_ci(const std::string& name) {
    if (std::string v = getenv_utf8(name.c_str()); !v.empty()) return v;
#ifdef _WIN32
    if (std::string v = getenv_utf8(lower(name).c_str()); !v.empty()) return v;
    std::string upper = name;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (std::string v = getenv_utf8(upper.c_str()); !v.empty()) return v;
#endif
    return {};
}

constexpr size_t kPageSize = 30;

// Strip the leading label segment from the full row string produced by
// format_{provider,model}_row so the picker can render id as the bold label
// and the remainder as dimmed secondary metadata without duplication.
std::string strip_label_prefix(const std::string& full, const std::string& label) {
    if (full.rfind(label, 0) == 0) {
        std::string rest = full.substr(label.size());
        // format_*_row separates label from metadata with two spaces.
        while (!rest.empty() && rest.front() == ' ') rest.erase(rest.begin());
        return rest;
    }
    return full;
}

} // namespace

std::vector<const ProviderEntry*>
filter_providers(const std::vector<const ProviderEntry*>& src, const std::string& query) {
    if (query.empty()) return src;
    std::vector<const ProviderEntry*> out;
    out.reserve(src.size());
    for (auto* p : src) {
        if (contains_ci(p->id, query) || contains_ci(p->name, query)) out.push_back(p);
    }
    return out;
}

std::vector<const ModelEntry*>
filter_models(const std::vector<const ModelEntry*>& src, const std::string& query) {
    if (query.empty()) return src;
    std::vector<const ModelEntry*> out;
    out.reserve(src.size());
    for (auto* m : src) {
        if (contains_ci(m->id, query)) out.push_back(m);
    }
    return out;
}

std::string format_provider_row(const ProviderEntry& p) {
    std::ostringstream oss;
    oss << p.id;
    if (p.id != p.name) oss << "  (" << p.name << ")";
    oss << "  models=" << p.models.size();
    if (p.doc) oss << "  doc=" << *p.doc;
    return oss.str();
}

std::vector<ConfigureProviderChoice> build_configure_provider_choices(
    const std::vector<const ProviderEntry*>& catalog_providers) {
    std::vector<ConfigureProviderChoice> choices;
    choices.reserve(catalog_providers.size() + 5);

    choices.push_back({
        ConfigureProviderKind::Account,
        "ACECode account",
        "Sign in with a browser, no key needed",
        nullptr,
    });
    choices.push_back({
        ConfigureProviderKind::CustomOpenAI,
        "Custom OpenAI-compatible API",
        "OpenAI chat/completions-style endpoint",
        nullptr,
    });
    choices.push_back({
        ConfigureProviderKind::CustomAnthropic,
        "Custom Anthropic-compatible API",
        "Anthropic Messages-style endpoint",
        nullptr,
    });

    auto append_preset = [&](const ProviderEntry& provider) {
        const std::string full = format_provider_row(provider);
        choices.push_back({
            ConfigureProviderKind::Catalog,
            provider.id,
            strip_label_prefix(full, provider.id),
            &provider,
        });
    };
    append_preset(acemodel_catalog_provider());

    choices.push_back({
        ConfigureProviderKind::Copilot,
        "GitHub Copilot",
        "Managed preset with GitHub device authentication",
        nullptr,
    });

    for (const ProviderEntry* provider : catalog_providers) {
        if (!provider || lower(provider->id) == "github-copilot" ||
            is_acemodel_provider_id(provider->id)) {
            continue;
        }
        append_preset(*provider);
    }
    return choices;
}

std::size_t default_configure_provider_index(
    const AppConfig& cfg,
    const std::vector<ConfigureProviderChoice>& choices) {
    if (choices.empty()) return 0;

    auto find_kind = [&](ConfigureProviderKind kind) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (choices[i].kind == kind) return i;
        }
        return std::nullopt;
    };

    if (cfg.provider == "openai") {
        if (cfg.openai.models_dev_provider_id.has_value() &&
            !cfg.openai.models_dev_provider_id->empty()) {
            const std::string wanted = lower(*cfg.openai.models_dev_provider_id);
            for (std::size_t i = 0; i < choices.size(); ++i) {
                const auto& choice = choices[i];
                if (choice.kind == ConfigureProviderKind::Catalog &&
                    choice.catalog_provider &&
                    lower(choice.catalog_provider->id) == wanted) {
                    return i;
                }
            }
        }
        return find_kind(ConfigureProviderKind::CustomOpenAI).value_or(0);
    }
    if (cfg.provider == "anthropic") {
        return find_kind(ConfigureProviderKind::CustomAnthropic).value_or(0);
    }
    if (cfg.provider == "copilot") {
        return find_kind(ConfigureProviderKind::Copilot).value_or(0);
    }
    return find_kind(ConfigureProviderKind::Account).value_or(0);
}

std::optional<std::size_t> run_configure_provider_picker(
    const std::vector<ConfigureProviderChoice>& choices,
    std::size_t default_index) {
    if (choices.empty()) return std::nullopt;

    std::vector<PickerItem> items;
    items.reserve(choices.size());
    std::size_t preset_count = 0;
    for (const auto& choice : choices) {
        items.push_back({choice.label, choice.secondary});
        if (choice.kind == ConfigureProviderKind::Copilot ||
            choice.kind == ConfigureProviderKind::Catalog) {
            ++preset_count;
        }
    }

    PickerOptions opts;
    opts.title = "Select or type a provider (" +
                 std::to_string(preset_count) + " presets + 2 custom APIs)";
    // Keep the input, status, and help rows visible on a conventional 80x24
    // terminal. Autocomplete makes scanning 30 rows at once unnecessary.
    opts.page_size = 10;
    opts.default_index = std::min(default_index, choices.size() - 1);
    opts.search_as_you_type = true;
    opts.search_placeholder = "Type a provider name or id";

    const PickerResult result = run_ftxui_picker(items, opts);
    if (result.cancelled || result.index >= choices.size()) return std::nullopt;
    return result.index;
}

std::string format_model_row(const ModelEntry& m) {
    std::ostringstream oss;
    oss << m.id;
    auto ctx = format_context(m.context);
    if (!ctx.empty()) oss << "  ctx=" << ctx;
    auto cost = format_cost(m.cost_input, m.cost_output);
    if (!cost.empty()) oss << "  " << cost;
    auto caps = format_capabilities(m);
    if (!caps.empty()) oss << "  " << caps;
    return oss.str();
}

std::string format_model_summary(const ModelEntry& m) {
    std::ostringstream oss;
    oss << "Selected model: " << m.id;
    if (!m.name.empty() && m.name != m.id) oss << " (" << m.name << ")";
    auto ctx = format_context(m.context);
    if (!ctx.empty()) oss << "\n  context:       " << ctx << " tokens";
    if (m.max_output) oss << "\n  max output:    " << *m.max_output << " tokens";
    auto cost = format_cost(m.cost_input, m.cost_output);
    if (!cost.empty()) oss << "\n  cost:          " << cost << " per 1M tokens";
    auto caps = format_capabilities(m);
    if (!caps.empty()) oss << "\n  capabilities:  " << caps;
    if (!m.input_modalities.empty()) {
        oss << "\n  input:         ";
        for (size_t i = 0; i < m.input_modalities.size(); ++i) {
            if (i) oss << ", ";
            oss << m.input_modalities[i];
        }
    }
    if (m.knowledge_cutoff) oss << "\n  knowledge:     " << *m.knowledge_cutoff;
    return oss.str();
}

std::string format_source_line(const AppConfig& cfg) {
    if (cfg.provider == "codex") return "codex";
    if (cfg.provider == "copilot") return "copilot";
    if (cfg.provider == "anthropic") return "anthropic (custom)";
    if (cfg.openai.models_dev_provider_id.has_value() &&
        !cfg.openai.models_dev_provider_id->empty()) {
        if (is_acemodel_provider_id(*cfg.openai.models_dev_provider_id)) {
            return "openai (provider=" + acemodel_catalog_provider().id + ")";
        }
        return "openai (provider=" + *cfg.openai.models_dev_provider_id + " via models.dev)";
    }
    return "openai (custom)";
}

std::optional<EnvKeyHit> lookup_env_key(const ProviderEntry& provider) {
    for (const auto& env : provider.env) {
        std::string v = env_get_ci(env);
        if (!v.empty()) {
            return EnvKeyHit{env, v};
        }
    }
    return std::nullopt;
}

const ProviderEntry* run_provider_picker(
    const std::vector<const ProviderEntry*>& providers_in) {
    if (providers_in.empty()) {
        std::cout << "No openai-compatible providers available in catalog.\n";
        return nullptr;
    }

    std::vector<PickerItem> items;
    items.reserve(providers_in.size());
    for (const ProviderEntry* p : providers_in) {
        std::string full = format_provider_row(*p);
        PickerItem it;
        it.label = p->id;
        it.secondary = strip_label_prefix(full, p->id);
        items.push_back(std::move(it));
    }

    PickerOptions opts;
    opts.title = "Select a provider";
    opts.page_size = kPageSize;
    opts.allow_custom = false;

    PickerResult r = run_ftxui_picker(items, opts);
    if (r.cancelled) return nullptr;
    if (r.index >= providers_in.size()) return nullptr;
    return providers_in[r.index];
}

ModelPickerResult run_model_picker(const ProviderEntry& provider,
                                   const std::string& default_model_id) {
    ModelPickerResult result;

    std::vector<const ModelEntry*> all_models;
    all_models.reserve(provider.models.size());
    for (const auto& m : provider.models) all_models.push_back(&m);

    if (all_models.empty()) {
        std::cout << "Provider '" << provider.id
                  << "' has no catalog models. Falling back to custom input.\n";
        std::string id = read_line("Model id", default_model_id);
        result.custom = true;
        result.model_id = id;
        result.cancelled = id.empty();
        return result;
    }

    std::vector<PickerItem> items;
    items.reserve(all_models.size());
    for (const ModelEntry* m : all_models) {
        std::string full = format_model_row(*m);
        PickerItem it;
        it.label = m->id;
        it.secondary = strip_label_prefix(full, m->id);
        items.push_back(std::move(it));
    }

    PickerOptions opts;
    opts.title = "Select a model for " + provider.id;
    if (!default_model_id.empty()) {
        opts.title += "  (current: " + default_model_id + ")";
    }
    opts.page_size = kPageSize;
    opts.allow_custom = true;
    if (!default_model_id.empty()) {
        for (size_t i = 0; i < all_models.size(); ++i) {
            if (all_models[i]->id == default_model_id) {
                opts.default_index = i;
                break;
            }
        }
    }

    PickerResult r = run_ftxui_picker(items, opts);
    if (r.cancelled) {
        result.cancelled = true;
        return result;
    }
    if (r.custom) {
        std::string id = read_line("Custom model id", default_model_id);
        result.custom = true;
        result.model_id = id;
        result.cancelled = id.empty();
        return result;
    }
    if (r.index >= all_models.size()) {
        result.cancelled = true;
        return result;
    }
    result.selected = all_models[r.index];
    result.model_id = all_models[r.index]->id;
    return result;
}

bool configure_openai_via_catalog(AppConfig& cfg) {
    auto providers = openai_compat_providers();
    if (providers.empty()) {
        std::cout << "models.dev catalog is unavailable; cannot browse.\n";
        return false;
    }

    const ProviderEntry* provider = run_provider_picker(providers);
    if (!provider) {
        std::cout << "Cancelled.\n";
        return false;
    }

    return configure_openai_from_provider_preset(cfg, *provider);
}

bool configure_openai_from_provider_preset(AppConfig& cfg,
                                           const ProviderEntry& provider) {
    std::cout << "\n--- Provider Preset Configuration ---\n";

    std::cout << "Selected provider: " << provider.id;
    if (provider.id != provider.name) std::cout << " (" << provider.name << ")";
    std::cout << std::endl;

    std::string base_default = provider.base_url.value_or(cfg.openai.base_url);
    cfg.openai.base_url = read_line("Base URL", base_default);

    auto env_hit = lookup_env_key(provider);
    std::string current_key = cfg.openai.api_key;
    if (env_hit) {
        std::cout << "API Key (env: " << env_hit->env_name
                  << " found, leave blank to keep using the env value): ";
        std::string typed;
        std::getline(std::cin, typed);
        if (typed.empty()) {
            cfg.openai.api_key.clear();
        } else {
            cfg.openai.api_key = typed;
        }
    } else {
        std::ostringstream env_names;
        for (size_t i = 0; i < provider.env.size(); ++i) {
            if (i) env_names << " / ";
            env_names << provider.env[i];
        }
        if (provider.env.empty()) env_names << "(none documented)";
        std::cout << "No env var (" << env_names.str() << ") found.\n";
        cfg.openai.api_key = read_password("API Key", current_key);
    }

    cfg.provider = "openai";
    cfg.openai.models_dev_provider_id = provider.id;

    auto picked = run_model_picker(provider, cfg.openai.model);
    if (picked.cancelled) {
        std::cout << "Model selection cancelled — keeping previous model: "
                  << cfg.openai.model << "\n";
    } else {
        cfg.openai.model = picked.model_id;
        if (picked.selected) {
            std::cout << "\n" << format_model_summary(*picked.selected) << "\n";
        } else {
            std::cout << "\nUsing custom model id: " << picked.model_id << "\n";
        }
    }
    return true;
}

} // namespace acecode
