// saved_models 实现:纯函数 parse + validate。
// 对应 openspec/changes/model-profiles 任务 1.2。
#include "config/saved_models.hpp"

#include "account_models.hpp"
#include "model_provider_registry.hpp"
#include "request_headers.hpp"
#include "config/builtin_model_catalog.hpp"
#include "utils/sha256.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>

namespace acecode {

namespace {

bool is_valid_capability_tag(const std::string& tag) {
    if (tag.empty()) return false;
    for (unsigned char ch : tag) {
        if (std::iscntrl(ch)) return false;
    }
    return true;
}

bool is_valid_reasoning_effort(const std::string& effort) {
    static const std::set<std::string> kEfforts{
        "minimal", "low", "medium", "high", "xhigh", "max"};
    return kEfforts.count(effort) != 0;
}

bool validate_reasoning_options(const ModelReasoningOptions& r,
                                std::string& err) {
    if (!r.supported) {
        if (r.mandatory || r.default_enabled || r.enabled.has_value() ||
            !r.supported_efforts.empty() || r.default_effort.has_value() ||
            r.effort.has_value() || r.supports_max_tokens ||
            r.max_tokens.has_value()) {
            err = "reasoning options are present but reasoning is unsupported";
            return false;
        }
        return true;
    }
    if (r.mandatory && !r.default_enabled) {
        err = "mandatory reasoning must be enabled by default";
        return false;
    }
    if (r.mandatory && r.enabled.has_value() && !*r.enabled) {
        err = "mandatory reasoning cannot be disabled";
        return false;
    }
    std::set<std::string> efforts;
    for (const auto& effort : r.supported_efforts) {
        if (!is_valid_reasoning_effort(effort) ||
            !efforts.insert(effort).second) {
            err = "reasoning supported_efforts contains an invalid value";
            return false;
        }
    }
    auto check_effort = [&](const std::optional<std::string>& effort,
                            const char* field) {
        if (!effort.has_value()) return true;
        if (!is_valid_reasoning_effort(*effort) ||
            efforts.count(*effort) == 0) {
            err = std::string("reasoning ") + field +
                  " is not in supported_efforts";
            return false;
        }
        return true;
    };
    if (!check_effort(r.default_effort, "default_effort") ||
        !check_effort(r.effort, "effort")) {
        return false;
    }
    if (r.max_tokens.has_value() &&
        (!r.supports_max_tokens || *r.max_tokens <= 0)) {
        err = "reasoning max_tokens requires positive supported token budgets";
        return false;
    }
    return true;
}

std::string trim_ascii(std::string value) {
    auto first = std::find_if_not(value.begin(), value.end(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
    });
    auto last = std::find_if_not(value.rbegin(), value.rend(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
    }).base();
    if (first >= last) return {};
    return std::string(first, last);
}

std::string ascii_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

bool is_acemodel_catalog_profile(const ModelProfile& profile) {
    if (ascii_lower(profile.provider) != "openai" ||
        !profile.models_dev_provider_id.has_value() ||
        ascii_lower(*profile.models_dev_provider_id) != "acemodel" ||
        profile.capabilities_source.value_or("") != "catalog") {
        return false;
    }

    // The explicit catalog provider identity must survive endpoint edits (for
    // example a user-selected proxy). Tying this to the official URL would
    // turn the generated fallback into a manual override after such an edit.
    const std::string model = ascii_lower(profile.model);
    return model == "aurora" || model == "starrylight" || model == "moonlight";
}

bool is_loopback_endpoint(const std::string& endpoint) {
    const std::string normalized = normalize_model_endpoint_identity(endpoint);
    const auto scheme_end = normalized.find("://");
    if (scheme_end == std::string::npos) return false;
    const auto authority_start = scheme_end + 3;
    const auto authority_end = normalized.find_first_of("/?#", authority_start);
    std::string authority = normalized.substr(
        authority_start,
        authority_end == std::string::npos
            ? std::string::npos
            : authority_end - authority_start);
    const auto at = authority.rfind('@');
    if (at != std::string::npos) authority.erase(0, at + 1);
    if (authority == "[::1]" || authority.rfind("[::1]:", 0) == 0) return true;
    const auto colon = authority.find(':');
    const std::string host = colon == std::string::npos
        ? authority
        : authority.substr(0, colon);
    return host == "localhost" || host == "127.0.0.1";
}

bool is_known_local_provider_id(const std::optional<std::string>& provider_id) {
    if (!provider_id.has_value()) return false;
    static const std::set<std::string> kLocalIds{
        "ollama", "lmstudio", "lm-studio", "llamacpp", "llama.cpp",
        "localai", "vllm"};
    return kLocalIds.count(ascii_lower(*provider_id)) != 0;
}

std::vector<std::string> parse_capabilities_array(const nlohmann::json& node) {
    std::vector<std::string> out;
    if (!node.is_array()) return out;
    for (const auto& item : node) {
        if (!item.is_string()) continue;
        std::string tag = item.get<std::string>();
        if (tag.empty()) continue;
        out.push_back(std::move(tag));
    }
    return out;
}

// 单条 entry 解析。失败时把错误塞进 err(已带 entry 索引/name 上下文)并返回 nullopt。
std::optional<ModelProfile> parse_one_entry(const nlohmann::json& node, std::size_t idx,
                                          std::string& err) {
    if (!node.is_object()) {
        std::ostringstream oss;
        oss << "saved_models[" << idx << "] is not an object";
        err = oss.str();
        return std::nullopt;
    }

    ModelProfile e;
    auto get_str = [&](const char* key, std::string& out) -> bool {
        if (!node.contains(key)) return false;
        if (!node[key].is_string()) return false;
        out = node[key].get<std::string>();
        return true;
    };

    if (!get_str("name", e.name) || e.name.empty()) {
        std::ostringstream oss;
        oss << "saved_models[" << idx << "] missing required field 'name'";
        err = oss.str();
        return std::nullopt;
    }
    if (!get_str("provider", e.provider) || e.provider.empty()) {
        std::ostringstream oss;
        oss << "saved_models[" << idx << "] (name='" << e.name
            << "') missing required field 'provider'";
        err = oss.str();
        return std::nullopt;
    }
    if (!is_known_model_provider(e.provider)) {
        std::ostringstream oss;
        oss << "saved_models[" << idx << "] (name='" << e.name
            << "') has unknown provider '" << e.provider
            << "' (expected 'openai', 'anthropic', 'copilot', 'grok', or 'codex')";
        err = oss.str();
        return std::nullopt;
    }
    if (!get_str("model", e.model) || e.model.empty()) {
        std::ostringstream oss;
        oss << "saved_models[" << idx << "] (name='" << e.name
            << "') missing required field 'model'";
        err = oss.str();
        return std::nullopt;
    }

    // base_url / api_key:openai/anthropic 必填;copilot/codex 忽略(允许字段缺失或为空)。
    get_str("base_url", e.base_url);
    get_str("api_key", e.api_key);

    if (node.contains("models_dev_provider_id") &&
        node["models_dev_provider_id"].is_string()) {
        std::string s = node["models_dev_provider_id"].get<std::string>();
        if (!s.empty()) e.models_dev_provider_id = std::move(s);
    }
    if (node.contains("context_window") && node["context_window"].is_number_integer()) {
        int context_window = node["context_window"].get<int>();
        if (context_window <= 0) {
            std::ostringstream oss;
            oss << "saved_models[" << idx << "] (name='" << e.name
                << "') has invalid context_window";
            err = oss.str();
            return std::nullopt;
        }
        e.context_window = context_window;
    }
    if (node.contains("stream_timeout_ms") && node["stream_timeout_ms"].is_number_integer()) {
        int stream_timeout_ms = node["stream_timeout_ms"].get<int>();
        if (stream_timeout_ms <= 0) {
            std::ostringstream oss;
            oss << "saved_models[" << idx << "] (name='" << e.name
                << "') has invalid stream_timeout_ms";
            err = oss.str();
            return std::nullopt;
        }
        e.stream_timeout_ms = stream_timeout_ms;
    }
    if (node.contains("capabilities")) {
        e.capabilities = parse_capabilities_array(node["capabilities"]);
    }
    if (node.contains("api_protocol")) {
        if (!node["api_protocol"].is_string()) {
            err = "saved_models[" + std::to_string(idx) +
                  "] field 'api_protocol' must be string";
            return std::nullopt;
        }
        e.api_protocol = node["api_protocol"].get<std::string>();
    }
    if (node.contains("endpoint_mode")) {
        if (!node["endpoint_mode"].is_string()) {
            err = "saved_models[" + std::to_string(idx) +
                  "] field 'endpoint_mode' must be string";
            return std::nullopt;
        }
        e.endpoint_mode = node["endpoint_mode"].get<std::string>();
    }
    if (node.contains("max_output_tokens")) {
        if (!node["max_output_tokens"].is_number_integer()) {
            err = "saved_models[" + std::to_string(idx) +
                  "] field 'max_output_tokens' must be integer";
            return std::nullopt;
        }
        const long long value = node["max_output_tokens"].get<long long>();
        if (value <= 0 || value > std::numeric_limits<int>::max()) {
            err = "saved_models[" + std::to_string(idx) +
                  "] has invalid max_output_tokens";
            return std::nullopt;
        }
        e.max_output_tokens = static_cast<int>(value);
    }
    if (node.contains("capabilities_source")) {
        if (!node["capabilities_source"].is_string()) {
            err = "saved_models[" + std::to_string(idx) +
                  "] field 'capabilities_source' must be string";
            return std::nullopt;
        }
        e.capabilities_source = node["capabilities_source"].get<std::string>();
    }
    if (node.contains("reasoning")) {
        std::string reasoning_err;
        auto reasoning = parse_model_reasoning_options(node["reasoning"],
                                                        reasoning_err);
        if (!reasoning.has_value()) {
            err = "saved_models[" + std::to_string(idx) +
                  "] has invalid reasoning: " + reasoning_err;
            return std::nullopt;
        }
        e.reasoning = std::move(*reasoning);
    }
    if (node.contains("sampling") && !node["sampling"].is_null()) {
        std::string sampling_err;
        auto sampling = parse_model_sampling_options(node["sampling"],
                                                     sampling_err);
        if (!sampling.has_value()) {
            err = "saved_models[" + std::to_string(idx) +
                  "] has invalid sampling: " + sampling_err;
            return std::nullopt;
        }
        e.sampling = *sampling;
    }
    if (node.contains("request_headers")) {
        std::ostringstream context;
        context << "saved_models[" << idx << "] (name='" << e.name << "')";
        auto parsed = parse_request_headers_json(node["request_headers"], context.str(), err);
        if (!parsed.has_value()) return std::nullopt;
        e.request_headers = std::move(*parsed);
    }
    if (node.contains("readonly") && node["readonly"].is_boolean()) {
        e.readonly = node["readonly"].get<bool>();
    }

    if (is_acemodel_catalog_profile(e)) {
        // Catalog-sourced ACEModel profiles follow the current built-in
        // metadata. Manual capability choices remain untouched because they
        // carry capabilities_source=manual and do not enter this branch.
        if (const ModelEntry* model = find_acemodel_catalog_model(e.model)) {
            e.capabilities = model_capability_tags(*model);
            if (e.reasoning.has_value()) {
                // The built-in catalog has stable vision/tool tags, while a
                // saved upstream /models declaration may add reasoning.
                // Reconcile that tag with the explicit declaration before
                // validating the profile, including last-good snapshots.
                e.capabilities.erase(
                    std::remove(e.capabilities.begin(), e.capabilities.end(),
                                "reasoning"),
                    e.capabilities.end());
                if (e.reasoning->supported) {
                    e.capabilities.push_back("reasoning");
                }
            }
        }

        // The previous first-party catalog and Windows seeder persisted 200K
        // as if it were a manual override. Normalize that generated value to
        // the new 250K fallback while keeping manual 200K overrides untouched.
        if (e.context_window == 200000) e.context_window = 250000;
    }

    if (!e.api_protocol.has_value() && model_profile_api_protocol(e) == "responses") {
        e.api_protocol = "responses";
    }
    return e;
}

} // namespace

std::optional<std::vector<ModelProfile>> parse_saved_models(const nlohmann::json& node,
                                                          std::string& err) {
    std::vector<ModelProfile> out;
    if (node.is_null()) return out;
    if (!node.is_array()) {
        err = "saved_models must be a JSON array";
        return std::nullopt;
    }
    out.reserve(node.size());
    for (std::size_t i = 0; i < node.size(); ++i) {
        auto entry = parse_one_entry(node[i], i, err);
        if (!entry.has_value()) return std::nullopt;
        out.push_back(std::move(*entry));
    }
    return out;
}

std::optional<std::vector<SavedModelNameRepair>>
repair_duplicate_saved_model_names(std::vector<ModelProfile>& entries,
                                   std::string& err) {
    constexpr std::uint32_t kShortHashSpace = 1u << 24;
    constexpr std::uint32_t kShortHashMask = kShortHashSpace - 1;

    err.clear();
    std::map<std::string, std::size_t> last_indices;
    std::set<std::string> occupied_names;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        last_indices[entries[i].name] = i;
        occupied_names.insert(entries[i].name);
    }

    std::vector<ModelProfile> repaired_entries = entries;
    std::vector<SavedModelNameRepair> repairs;
    for (std::size_t i = 0; i < repaired_entries.size(); ++i) {
        const std::string original_name = repaired_entries[i].name;
        if (last_indices[original_name] == i) continue;

        std::string hash_input = original_name;
        hash_input.push_back('\0');
        hash_input += std::to_string(i);
        const std::string digest = sha256_hex(hash_input);
        const std::uint32_t hash_start = static_cast<std::uint32_t>(
            std::stoul(digest.substr(0, 6), nullptr, 16));

        bool found = false;
        for (std::uint32_t offset = 0; offset < kShortHashSpace; ++offset) {
            const std::uint32_t suffix_value =
                (hash_start + offset) & kShortHashMask;
            std::ostringstream suffix;
            suffix << std::hex << std::nouppercase << std::setfill('0')
                   << std::setw(6) << suffix_value;
            std::string candidate = original_name + "-" + suffix.str();
            if (!occupied_names.insert(candidate).second) continue;

            repaired_entries[i].name = candidate;
            repairs.push_back({i, original_name, std::move(candidate)});
            found = true;
            break;
        }
        if (!found) {
            err = "saved_models duplicate name '" + original_name +
                  "' has no available 6-hex repair suffix";
            return std::nullopt;
        }
    }

    entries = std::move(repaired_entries);
    return repairs;
}

bool validate_saved_models(const std::vector<ModelProfile>& entries,
                           const std::string& default_name,
                           std::string& err) {
    std::set<std::string> seen_names;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (e.name.empty()) {
            std::ostringstream oss;
            oss << "saved_models[" << i << "] has empty name";
            err = oss.str();
            return false;
        }
        if (!e.name.empty() && e.name.front() == '(') {
            std::ostringstream oss;
            oss << "saved_models[" << i << "] name '" << e.name
                << "' uses reserved prefix '(' (reserved for ACECode-synthesized "
                   "names like \"(session:...)\")";
            err = oss.str();
            return false;
        }
        if (seen_names.count(e.name)) {
            std::ostringstream oss;
            oss << "saved_models has duplicate name '" << e.name << "'";
            err = oss.str();
            return false;
        }
        seen_names.insert(e.name);

        if (e.provider == "openai" || e.provider == "anthropic") {
            if (e.base_url.empty()) {
                std::ostringstream oss;
                oss << "saved_models entry '" << e.name
                    << "' (provider=" << e.provider << ") requires non-empty base_url";
                err = oss.str();
                return false;
            }
            if (e.api_key.empty() && !model_profile_allows_no_api_key(e)) {
                std::ostringstream oss;
                oss << "saved_models entry '" << e.name
                    << "' (provider=" << e.provider << ") requires non-empty api_key";
                err = oss.str();
                return false;
            }
        } else if (!e.request_headers.empty()) {
            std::ostringstream oss;
            oss << "saved_models entry '" << e.name
                << "' has request_headers but provider is not openai or anthropic";
            err = oss.str();
            return false;
        }
        if (e.provider == "copilot" || e.provider == "grok") {
            if (!e.base_url.empty() || !e.api_key.empty()) {
                err = "saved_models entry '" + e.name +
                      "' cannot customize managed provider endpoint or credentials";
                return false;
            }
            if (e.endpoint_mode.has_value() || e.reasoning.has_value() ||
                e.max_output_tokens.has_value() || !e.sampling.empty() ||
                (e.provider == "grok" && e.stream_timeout_ms.has_value())) {
                err = "saved_models entry '" + e.name +
                      "' contains unsupported managed provider runtime options";
                return false;
            }
        }
        if (e.api_protocol.has_value()) {
            if (e.provider != "openai") {
                err = "saved_models entry '" + e.name +
                      "' cannot use api_protocol for this provider";
                return false;
            }
            if (*e.api_protocol != "chat_completions" &&
                *e.api_protocol != "responses") {
                err = "saved_models entry '" + e.name +
                      "' has unknown api_protocol";
                return false;
            }
        }
        if (e.endpoint_mode.has_value()) {
            if (*e.endpoint_mode != "base_url" &&
                *e.endpoint_mode != "full_url") {
                err = "saved_models entry '" + e.name +
                      "' has unknown endpoint_mode";
                return false;
            }
            if (*e.endpoint_mode == "full_url" &&
                (e.provider != "openai" ||
                 e.models_dev_provider_id.has_value())) {
                err = "saved_models entry '" + e.name +
                      "' cannot use full_url for this provider";
                return false;
            }
        }
        if (e.max_output_tokens.has_value() && *e.max_output_tokens <= 0) {
            err = "saved_models entry '" + e.name +
                  "' has invalid max_output_tokens";
            return false;
        }
        if (!e.sampling.empty()) {
            std::string sampling_err;
            if (!validate_model_sampling_support(e, sampling_err)) {
                err = "saved_models entry '" + e.name +
                      "' has invalid sampling: " + sampling_err;
                return false;
            }
        }
        if (e.capabilities_source.has_value() &&
            *e.capabilities_source != "catalog" &&
            *e.capabilities_source != "manual") {
            err = "saved_models entry '" + e.name +
                  "' has invalid capabilities_source";
            return false;
        }
        if (e.reasoning.has_value()) {
            std::string reasoning_err;
            if (!validate_reasoning_options(*e.reasoning, reasoning_err)) {
                err = "saved_models entry '" + e.name +
                      "' has invalid reasoning: " + reasoning_err;
                return false;
            }
            if (e.capabilities_source.has_value()) {
                const bool declared = std::find(
                    e.capabilities.begin(), e.capabilities.end(), "reasoning") !=
                    e.capabilities.end();
                if (declared != e.reasoning->supported) {
                    err = "saved_models entry '" + e.name +
                          "' has inconsistent reasoning capability metadata";
                    return false;
                }
            }
            if (e.reasoning->max_tokens.has_value() &&
                e.max_output_tokens.has_value() &&
                *e.max_output_tokens <= *e.reasoning->max_tokens) {
                err = "saved_models entry '" + e.name +
                      "' requires max_output_tokens greater than reasoning max_tokens";
                return false;
            }
            if (e.provider == "anthropic") {
                if (e.reasoning->max_tokens.has_value() &&
                    e.max_output_tokens.value_or(4096) <=
                        *e.reasoning->max_tokens) {
                    err = "saved_models entry '" + e.name +
                          "' requires Anthropic max_output_tokens greater than "
                          "reasoning max_tokens";
                    return false;
                }
            }
        }
        if (e.context_window.has_value() && *e.context_window <= 0) {
            std::ostringstream oss;
            oss << "saved_models entry '" << e.name
                << "' has invalid context_window";
            err = oss.str();
            return false;
        }
        if (e.stream_timeout_ms.has_value() && *e.stream_timeout_ms <= 0) {
            std::ostringstream oss;
            oss << "saved_models entry '" << e.name
                << "' has invalid stream_timeout_ms";
            err = oss.str();
            return false;
        }
        std::set<std::string> seen_capabilities;
        for (const auto& tag : e.capabilities) {
            if (!is_valid_capability_tag(tag)) {
                std::ostringstream oss;
                oss << "saved_models entry '" << e.name
                    << "' has invalid capability tag";
                err = oss.str();
                return false;
            }
            if (!seen_capabilities.insert(tag).second) {
                std::ostringstream oss;
                oss << "saved_models entry '" << e.name
                    << "' has duplicate capability '" << tag << "'";
                err = oss.str();
                return false;
            }
        }
        if (!e.request_headers.empty()) {
            std::string headers_err;
            if (!validate_request_headers(e.request_headers, headers_err)) {
                std::ostringstream oss;
                oss << "saved_models entry '" << e.name << "' invalid "
                    << headers_err;
                err = oss.str();
                return false;
            }
        }
        // copilot/codex:不需要 base_url / api_key,model 已在 parse 阶段检验非空。
    }

    if (!default_name.empty() && !is_account_model_name(default_name)) {
        if (!seen_names.count(default_name)) {
            std::ostringstream oss;
            oss << "default_model_name '" << default_name
                << "' does not match any saved_models entry";
            err = oss.str();
            return false;
        }
    }
    return true;
}

std::optional<ModelReasoningOptions> parse_model_reasoning_options(
    const nlohmann::json& node,
    std::string& err) {
    if (!node.is_object()) {
        err = "reasoning must be an object";
        return std::nullopt;
    }
    ModelReasoningOptions result;
    auto required_bool = [&](const char* key, bool& out) {
        auto it = node.find(key);
        if (it == node.end() || !it->is_boolean()) {
            if (err.empty()) err = std::string("reasoning field '") + key +
                                   "' must be boolean";
            return false;
        }
        out = it->get<bool>();
        return true;
    };
    if (!required_bool("supported", result.supported) ||
        !required_bool("mandatory", result.mandatory) ||
        !required_bool("default_enabled", result.default_enabled) ||
        !required_bool("supports_max_tokens", result.supports_max_tokens)) {
        return std::nullopt;
    }
    if (auto it = node.find("enabled"); it != node.end() && !it->is_null()) {
        if (!it->is_boolean()) {
            err = "reasoning field 'enabled' must be boolean or null";
            return std::nullopt;
        }
        result.enabled = it->get<bool>();
    }
    auto efforts_it = node.find("supported_efforts");
    if (efforts_it == node.end() || !efforts_it->is_array()) {
        err = "reasoning field 'supported_efforts' must be an array";
        return std::nullopt;
    }
    for (const auto& item : *efforts_it) {
        if (!item.is_string()) {
            err = "reasoning supported_efforts must contain strings";
            return std::nullopt;
        }
        result.supported_efforts.push_back(item.get<std::string>());
    }
    auto optional_string = [&](const char* key,
                               std::optional<std::string>& out) {
        auto it = node.find(key);
        if (it == node.end() || it->is_null()) return true;
        if (!it->is_string()) {
            err = std::string("reasoning field '") + key +
                  "' must be string or null";
            return false;
        }
        out = it->get<std::string>();
        return true;
    };
    if (!optional_string("default_effort", result.default_effort) ||
        !optional_string("effort", result.effort)) {
        return std::nullopt;
    }
    if (auto it = node.find("max_tokens"); it != node.end() && !it->is_null()) {
        if (!it->is_number_integer()) {
            err = "reasoning field 'max_tokens' must be integer or null";
            return std::nullopt;
        }
        const long long value = it->get<long long>();
        if (value <= 0 || value > std::numeric_limits<int>::max()) {
            err = "reasoning max_tokens must be positive";
            return std::nullopt;
        }
        result.max_tokens = static_cast<int>(value);
    }
    if (!validate_reasoning_options(result, err)) return std::nullopt;
    return result;
}

nlohmann::json model_reasoning_options_to_json(
    const ModelReasoningOptions& options) {
    nlohmann::json result{
        {"supported", options.supported},
        {"mandatory", options.mandatory},
        {"default_enabled", options.default_enabled},
        {"supported_efforts", options.supported_efforts},
        {"supports_max_tokens", options.supports_max_tokens},
    };
    if (options.enabled.has_value()) result["enabled"] = *options.enabled;
    if (options.default_effort.has_value()) {
        result["default_effort"] = *options.default_effort;
    }
    if (options.effort.has_value()) result["effort"] = *options.effort;
    if (options.max_tokens.has_value()) result["max_tokens"] = *options.max_tokens;
    return result;
}

std::optional<ModelSamplingOptions> parse_model_sampling_options(
    const nlohmann::json& node,
    std::string& err) {
    if (!node.is_object()) {
        err = "sampling must be an object";
        return std::nullopt;
    }
    ModelSamplingOptions result;
    auto optional_number = [&](const char* key, std::optional<double>& out) {
        auto it = node.find(key);
        if (it == node.end() || it->is_null()) return true;
        if (!it->is_number()) {
            err = std::string("sampling field '") + key + "' must be a number or null";
            return false;
        }
        out = it->get<double>();
        return true;
    };
    if (!optional_number("temperature", result.temperature) ||
        !optional_number("top_p", result.top_p) ||
        !optional_number("min_p", result.min_p)) {
        return std::nullopt;
    }
    if (auto it = node.find("top_k"); it != node.end() && !it->is_null()) {
        if (!it->is_number_integer()) {
            err = "sampling field 'top_k' must be an integer or null";
            return std::nullopt;
        }
        // 先按 long long 读,超出 int 的值交给范围校验报错,而不是静默截断。
        const long long value = it->get<long long>();
        if (value <= 0 || value > std::numeric_limits<int>::max()) {
            err = "sampling top_k must be a positive integer";
            return std::nullopt;
        }
        result.top_k = static_cast<int>(value);
    }
    if (!validate_model_sampling_ranges(result, err)) return std::nullopt;
    return result;
}

std::optional<ModelSamplingOptions> parse_model_sampling_overrides(
    const nlohmann::json& node, std::string& err) {
    if (node.is_null()) return ModelSamplingOptions{};
    if (node.is_object()) {
        for (const auto& item : node.items()) {
            if (item.key() != "temperature" && item.key() != "top_p" &&
                item.key() != "top_k" && item.key() != "min_p") {
                err = "unknown sampling field: " + item.key();
                return std::nullopt;
            }
        }
    }
    return parse_model_sampling_options(node, err);
}

ModelSamplingOptions merge_model_sampling_options(
    ModelSamplingOptions defaults, const ModelSamplingOptions& overrides) {
    if (overrides.temperature) defaults.temperature = overrides.temperature;
    if (overrides.top_p) defaults.top_p = overrides.top_p;
    if (overrides.top_k) defaults.top_k = overrides.top_k;
    if (overrides.min_p) defaults.min_p = overrides.min_p;
    return defaults;
}

nlohmann::json model_sampling_overrides_schema() {
    using json = nlohmann::json;
    return {
        {"type", json::array({"object", "null"})},
        {"description", "Optional per-agent sampling overrides. Fields inherit from the "
                        "selected expert, then the model profile when omitted or null. "
                        "Only use parameters supported by the selected provider/protocol."},
        {"additionalProperties", false},
        {"properties", {
            {"temperature", {{"type", json::array({"number", "null"})}, {"minimum", 0}, {"maximum", 2}}},
            {"top_p", {{"type", json::array({"number", "null"})}, {"exclusiveMinimum", 0}, {"maximum", 1}}},
            {"top_k", {{"type", json::array({"integer", "null"})}, {"minimum", 1}, {"maximum", 2147483647}}},
            {"min_p", {{"type", json::array({"number", "null"})}, {"minimum", 0}, {"maximum", 1}}},
        }},
    };
}

nlohmann::json model_sampling_options_to_json(
    const ModelSamplingOptions& options) {
    nlohmann::json result = nlohmann::json::object();
    if (options.temperature.has_value()) result["temperature"] = *options.temperature;
    if (options.top_p.has_value()) result["top_p"] = *options.top_p;
    if (options.top_k.has_value()) result["top_k"] = *options.top_k;
    if (options.min_p.has_value()) result["min_p"] = *options.min_p;
    return result;
}

bool validate_model_sampling_ranges(const ModelSamplingOptions& options,
                                    std::string& err) {
    if (options.temperature.has_value() &&
        (!std::isfinite(*options.temperature) || *options.temperature < 0.0 ||
         *options.temperature > 2.0)) {
        err = "sampling temperature must be between 0 and 2";
        return false;
    }
    if (options.top_p.has_value() &&
        (!std::isfinite(*options.top_p) || *options.top_p <= 0.0 ||
         *options.top_p > 1.0)) {
        err = "sampling top_p must be greater than 0 and at most 1";
        return false;
    }
    if (options.top_k.has_value() && *options.top_k <= 0) {
        err = "sampling top_k must be a positive integer";
        return false;
    }
    if (options.min_p.has_value() &&
        (!std::isfinite(*options.min_p) || *options.min_p < 0.0 ||
         *options.min_p > 1.0)) {
        err = "sampling min_p must be between 0 and 1";
        return false;
    }
    return true;
}

bool validate_model_sampling_support(const ModelProfile& profile,
                                     std::string& err) {
    const ModelSamplingOptions& sampling = profile.sampling;
    if (sampling.empty()) return true;
    if (!validate_model_sampling_ranges(sampling, err)) return false;
    if (profile.provider == "anthropic") {
        if (sampling.min_p.has_value()) {
            err = "sampling min_p is not supported by Anthropic";
            return false;
        }
        if (sampling.temperature.has_value() && *sampling.temperature > 1.0) {
            err = "sampling temperature must be between 0 and 1 for Anthropic";
            return false;
        }
        return true;
    }
    if (profile.provider == "openai") {
        // Responses 协议没有 top_k / min_p,转换请求时会被丢掉,这里直接拒绝。
        if (model_profile_api_protocol(profile) == "responses" &&
            (sampling.top_k.has_value() || sampling.min_p.has_value())) {
            err = "sampling top_k and min_p require the chat_completions API protocol";
            return false;
        }
        return true;
    }
    err = "sampling is not supported by provider '" + profile.provider + "'";
    return false;
}

std::string model_profile_api_protocol(const ModelProfile& profile) {
    if (profile.api_protocol.has_value()) return *profile.api_protocol;
    if (profile.provider == "openai" && profile.models_dev_provider_id.has_value() &&
        is_acemodel_provider_id(*profile.models_dev_provider_id)) {
        return "responses";
    }
    return "chat_completions";
}

bool model_profile_allows_no_api_key(const ModelProfile& profile) {
    if (profile.provider == "copilot" || profile.provider == "grok") return true;
    if (profile.provider != "openai") return false;
    return is_known_local_provider_id(profile.models_dev_provider_id) ||
           is_loopback_endpoint(profile.base_url);
}

std::string normalize_model_endpoint_identity(const std::string& value) {
    std::string normalized = trim_ascii(value);
    auto suffix_start = normalized.find_first_of("?#");
    auto path_end = suffix_start == std::string::npos
        ? normalized.size()
        : suffix_start;
    while (path_end > 0 && normalized[path_end - 1] == '/') {
        normalized.erase(path_end - 1, 1);
        --path_end;
    }
    const auto scheme_end = normalized.find("://");
    if (scheme_end == std::string::npos) return normalized;
    const std::string scheme = ascii_lower(normalized.substr(0, scheme_end));
    const auto authority_start = scheme_end + 3;
    const auto authority_end = normalized.find_first_of("/?#", authority_start);
    const auto lower_end = authority_end == std::string::npos
        ? normalized.size()
        : authority_end;
    std::transform(normalized.begin(), normalized.begin() + lower_end,
                   normalized.begin(), [](unsigned char ch) {
                       return static_cast<char>(std::tolower(ch));
                   });
    const std::string default_port = scheme == "http"
        ? ":80"
        : (scheme == "https" ? ":443" : std::string{});
    if (!default_port.empty()) {
        const auto current_authority_end =
            normalized.find_first_of("/?#", authority_start);
        const auto end = current_authority_end == std::string::npos
            ? normalized.size()
            : current_authority_end;
        if (end >= authority_start + default_port.size() &&
            normalized.compare(end - default_port.size(), default_port.size(),
                               default_port) == 0) {
            normalized.erase(end - default_port.size(), default_port.size());
        }
    }
    return normalized;
}

bool is_acemodel_catalog_context_fallback(const ModelProfile& profile) {
    if (!is_acemodel_catalog_profile(profile) ||
        !profile.context_window.has_value()) {
        return false;
    }
    return *profile.context_window == 200000 || *profile.context_window == 250000;
}

bool model_reasoning_options_equal(const ModelReasoningOptions& left,
                                   const ModelReasoningOptions& right) {
    return left.supported == right.supported &&
           left.mandatory == right.mandatory &&
           left.default_enabled == right.default_enabled &&
           left.enabled == right.enabled &&
           left.supported_efforts == right.supported_efforts &&
           left.default_effort == right.default_effort &&
           left.effort == right.effort &&
           left.supports_max_tokens == right.supports_max_tokens &&
           left.max_tokens == right.max_tokens;
}

bool model_sampling_options_equal(const ModelSamplingOptions& left,
                                  const ModelSamplingOptions& right) {
    return left.temperature == right.temperature &&
           left.top_p == right.top_p &&
           left.top_k == right.top_k &&
           left.min_p == right.min_p;
}

bool model_profiles_equal(const ModelProfile& left,
                          const ModelProfile& right) {
    const bool reasoning_equal =
        left.reasoning.has_value() == right.reasoning.has_value() &&
        (!left.reasoning.has_value() ||
         model_reasoning_options_equal(*left.reasoning, *right.reasoning));
    return left.name == right.name &&
           left.provider == right.provider &&
           left.base_url == right.base_url &&
           left.api_key == right.api_key &&
           left.model == right.model &&
           left.models_dev_provider_id == right.models_dev_provider_id &&
           left.context_window == right.context_window &&
           left.stream_timeout_ms == right.stream_timeout_ms &&
           left.capabilities == right.capabilities &&
           left.endpoint_mode == right.endpoint_mode &&
           left.api_protocol == right.api_protocol &&
           left.max_output_tokens == right.max_output_tokens &&
           left.capabilities_source == right.capabilities_source &&
           reasoning_equal &&
           model_sampling_options_equal(left.sampling, right.sampling) &&
           left.request_headers == right.request_headers &&
           left.readonly == right.readonly;
}

bool saved_model_lists_equal(const std::vector<ModelProfile>& left,
                             const std::vector<ModelProfile>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (!model_profiles_equal(left[index], right[index])) return false;
    }
    return true;
}

} // namespace acecode
