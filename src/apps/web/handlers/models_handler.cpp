#include "models_handler.hpp"

#include "config/model_provider_registry.hpp"
#include "config/request_headers.hpp"
#include "config/builtin_model_catalog.hpp"
#include "provider/model_context_metadata.hpp"
#include "utils/sha256.hpp"
#include "network/proxy_resolver.hpp"
#include "utils/state_file.hpp"

#include <cpr/cpr.h>

#include <algorithm>
#include <cctype>
#include <set>
#include <string>

namespace acecode::web {

OpenAiModelsProbeResult probe_openai_models(
    const ModelProbeRequest& request, const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) return {};
    std::string base = request.base_url;
    while (!base.empty() && base.back() == '/') base.pop_back();
    const std::string url = base + "/models";
    cpr::Header headers = {{"Content-Type", "application/json"}};
    add_acemodel_client_marker(headers, base);
    if (!request.api_key.empty()) headers["Authorization"] = "Bearer " + request.api_key;
    std::string header_error;
    const auto resolved = resolve_request_headers(request.request_headers, header_error);
    if (!resolved) return {{}, "INVALID_REQUEST_HEADER", header_error};
    for (const auto& [key, value] : *resolved) headers[key] = value;
    const auto proxy = network::proxy_options_for(url);
    const auto response = cpr::Get(
        cpr::Url{url}, headers, network::build_ssl_options(proxy),
        proxy.proxies, proxy.auth, cpr::Timeout{10000},
        cpr::ProgressCallback{[cancel](cpr::cpr_off_t, cpr::cpr_off_t,
                                     cpr::cpr_off_t, cpr::cpr_off_t, intptr_t) {
            return !cancel || !cancel->load();
        }});
    if (cancel && cancel->load()) return {};
    if (response.status_code == 0) return {{}, "PROBE_FAILED", response.error.message};
    if (response.status_code < 200 || response.status_code >= 300) {
        return {{}, "PROBE_HTTP_ERROR",
                "upstream returned HTTP " + std::to_string(response.status_code)};
    }
    try {
        auto models = parse_openai_models(nlohmann::json::parse(response.text));
        if (is_acemodel_base_url(request.base_url)) apply_acemodel_context_fallbacks(models);
        return {std::move(models), {}, {}};
    } catch (const std::exception& error) {
        return {{}, "PROBE_BAD_JSON", error.what()};
    }
}

// Anthropic Models API:GET <base_url>/models,与运行时的 <base_url>/messages 同一个前缀;
// 认证走 x-api-key + anthropic-version。分页用 has_more / last_id → after_id,
// 页数设上限,防止网关一直返回 has_more 造成死循环。
OpenAiModelsProbeResult probe_anthropic_models(
    const ModelProbeRequest& request, const std::atomic<bool>* cancel) {
    constexpr int kMaxPages = 10;
    if (cancel && cancel->load()) return {};
    std::string base = request.base_url;
    while (!base.empty() && base.back() == '/') base.pop_back();
    cpr::Header headers = {
        {"Content-Type", "application/json"},
        {"anthropic-version", "2023-06-01"},
    };
    add_acemodel_client_marker(headers, base);
    if (!request.api_key.empty()) headers["x-api-key"] = request.api_key;
    std::string header_error;
    const auto resolved = resolve_request_headers(request.request_headers, header_error);
    if (!resolved) return {{}, "INVALID_REQUEST_HEADER", header_error};
    for (const auto& [key, value] : *resolved) headers[key] = value;

    nlohmann::json merged = {{"data", nlohmann::json::array()}};
    std::string after_id;
    for (int page = 0; page < kMaxPages; ++page) {
        cpr::Parameters parameters{{"limit", "1000"}};
        if (!after_id.empty()) parameters.Add({"after_id", after_id});
        const std::string url = base + "/models";
        const auto proxy = network::proxy_options_for(url);
        const auto response = cpr::Get(
            cpr::Url{url}, headers, parameters, network::build_ssl_options(proxy),
            proxy.proxies, proxy.auth, cpr::Timeout{10000},
            cpr::ProgressCallback{[cancel](cpr::cpr_off_t, cpr::cpr_off_t,
                                         cpr::cpr_off_t, cpr::cpr_off_t, intptr_t) {
                return !cancel || !cancel->load();
            }});
        if (cancel && cancel->load()) return {};
        if (response.status_code == 0) return {{}, "PROBE_FAILED", response.error.message};
        if (response.status_code < 200 || response.status_code >= 300) {
            return {{}, "PROBE_HTTP_ERROR",
                    "upstream returned HTTP " + std::to_string(response.status_code)};
        }
        nlohmann::json body;
        try {
            body = nlohmann::json::parse(response.text);
        } catch (const std::exception& error) {
            return {{}, "PROBE_BAD_JSON", error.what()};
        }
        // 不分页的兼容网关可能直接回数组或 OpenAI 形状,原样交给通用解析。
        if (!body.is_object() || !body.contains("data") || !body["data"].is_array()) {
            return {parse_openai_models(body), {}, {}};
        }
        for (auto& item : body["data"]) merged["data"].push_back(std::move(item));
        const auto last = body.find("last_id");
        if (!body.value("has_more", false) || last == body.end() || !last->is_string() ||
            last->get<std::string>().empty() || last->get<std::string>() == after_id) {
            break;
        }
        after_id = last->get<std::string>();
    }
    return {parse_openai_models(merged), {}, {}};
}

OpenAiModelsProbeResult probe_connection_models(
    const ModelProbeRequest& request, const std::atomic<bool>* cancel) {
    return request.provider == "anthropic"
        ? probe_anthropic_models(request, cancel)
        : probe_openai_models(request, cancel);
}

namespace {

// 构造单个条目的模型管理 JSON。该响应只从经过认证的模型路由返回，
// 因而保留 API Key 原值供编辑弹窗回填；调用方不得记录该对象。
nlohmann::json entry_to_json(const ModelProfile& entry) {
    nlohmann::json o;
    o["name"]      = entry.name;
    o["provider"]  = entry.provider;
    o["model"]     = entry.model;
    if (!entry.base_url.empty()) o["base_url"] = entry.base_url;
    o["api_key"] = entry.api_key;
    o["has_api_key"] = !entry.api_key.empty();
    if (entry.models_dev_provider_id.has_value()) {
        o["models_dev_provider_id"] = *entry.models_dev_provider_id;
    }
    if (entry.context_window.has_value() && *entry.context_window > 0) {
        o["context_window"] = *entry.context_window;
    }
    if (entry.stream_timeout_ms.has_value() && *entry.stream_timeout_ms > 0) {
        o["stream_timeout_ms"] = *entry.stream_timeout_ms;
    }
    if (!entry.capabilities.empty()) {
        o["capabilities"] = entry.capabilities;
    }
    if (entry.api_protocol.has_value() || model_profile_api_protocol(entry) == "responses") {
        o["api_protocol"] = model_profile_api_protocol(entry);
    }
    if (entry.endpoint_mode.has_value()) {
        o["endpoint_mode"] = *entry.endpoint_mode;
    }
    if (entry.max_output_tokens.has_value()) {
        o["max_output_tokens"] = *entry.max_output_tokens;
    }
    if (entry.capabilities_source.has_value()) {
        o["capabilities_source"] = *entry.capabilities_source;
    }
    if (entry.reasoning.has_value()) {
        o["reasoning"] = model_reasoning_options_to_json(*entry.reasoning);
    }
    if (!entry.sampling.empty()) {
        o["sampling"] = model_sampling_options_to_json(entry.sampling);
    }
    if (!entry.request_headers.empty()) {
        o["request_headers"] = entry.request_headers;
    }
    return o;
}

std::optional<ModelReasoningOptions> parse_discovered_reasoning(
    const nlohmann::json& declaration) {
    if (!declaration.is_object()) return std::nullopt;
    const auto efforts = declaration.find("supported_efforts");
    if (efforts == declaration.end() || !efforts->is_array() || efforts->empty()) {
        return std::nullopt;
    }
    nlohmann::json normalized{
        {"supported", true},
        {"mandatory", false},
        {"default_enabled", true},
        {"supported_efforts", *efforts},
        {"supports_max_tokens", false},
    };
    if (const auto effort = declaration.find("default_effort");
        effort != declaration.end()) {
        if (!effort->is_string()) return std::nullopt;
        normalized["default_effort"] = *effort;
    }
    std::string error;
    return parse_model_reasoning_options(normalized, error);
}

} // namespace

std::string model_probe_connection_fingerprint(const ModelProbeRequest& request) {
    std::string base_url = request.base_url;
    while (!base_url.empty() &&
           std::isspace(static_cast<unsigned char>(base_url.front()))) {
        base_url.erase(base_url.begin());
    }
    while (!base_url.empty() &&
           std::isspace(static_cast<unsigned char>(base_url.back()))) {
        base_url.pop_back();
    }
    while (!base_url.empty() && base_url.back() == '/') base_url.pop_back();

    nlohmann::json headers = nlohmann::json::object();
    for (const auto& [name, value] : request.request_headers) {
        headers[name] = value;
    }
    const nlohmann::json identity = {
        {"version", 1},
        {"catalog_provider_id",
         request.catalog_provider_id.empty()
             ? request.provider
             : request.catalog_provider_id},
        {"provider", request.provider},
        {"base_url", base_url},
        {"api_key", request.api_key},
        {"request_headers", std::move(headers)},
    };
    return sha256_hex(identity.dump());
}

std::map<std::string, std::vector<std::string>>
model_probe_capabilities(const ModelProbeRequest& request,
                         const std::vector<std::string>& model_ids,
                         const std::map<std::string,
                             std::optional<ModelReasoningOptions>>& reasoning) {
    if (!is_acemodel_provider_id(request.catalog_provider_id) &&
        !is_acemodel_base_url(request.base_url)) {
        return {};
    }

    std::map<std::string, std::vector<std::string>> result;
    for (const auto& id : model_ids) {
        const ModelEntry* model = find_acemodel_catalog_model(id);
        auto capabilities = model ? model_capability_tags(*model)
                                  : std::vector<std::string>{};
        capabilities.erase(std::remove(capabilities.begin(), capabilities.end(),
                                       "reasoning"), capabilities.end());
        const auto declared = reasoning.find(id);
        if (declared != reasoning.end() && declared->second.has_value() &&
            declared->second->supported &&
            !declared->second->supported_efforts.empty()) {
            capabilities.push_back("reasoning");
        }
        if (!capabilities.empty()) {
            result.emplace(id, std::move(capabilities));
        }
    }
    return result;
}

nlohmann::json model_probe_reasoning_to_json(
    const std::vector<std::string>& model_ids,
    const std::map<std::string, std::optional<ModelReasoningOptions>>& reasoning) {
    nlohmann::json result = nlohmann::json::object();
    for (const auto& id : model_ids) {
        const auto found = reasoning.find(id);
        result[id] = found != reasoning.end() && found->second.has_value()
            ? model_reasoning_options_to_json(*found->second)
            : nlohmann::json(nullptr);
    }
    return result;
}

nlohmann::json list_desktop_models(const AppConfig& cfg) {
    auto result = nlohmann::json::array();
    if (!cfg.desktop_catalog) return result;
    const auto& catalog = *cfg.desktop_catalog;
    for (const auto& entry : catalog.profiles) {
        auto row = entry_to_json(entry);
        row.erase("api_key");
        row.erase("has_api_key");
        row["managed"] = true;
        auto rate = catalog.input_multipliers.find(entry.model);
        if (rate != catalog.input_multipliers.end()) row["input_multiplier"] = rate->second;
        result.push_back(std::move(row));
    }
    return result;
}

nlohmann::json list_models(const AppConfig& cfg) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& entry : cfg.saved_models) {
        if (!is_runtime_model_provider_enabled(entry.provider)) continue;
        arr.push_back(entry_to_json(entry));
    }
    return arr;
}

std::optional<ModelProfile>
find_model_by_name(const AppConfig& cfg, const std::string& name) {
    if (cfg.desktop_catalog) {
        for (const auto& managed : cfg.desktop_catalog->profiles) {
            if (managed.name == name) return managed;
        }
    }
    for (const auto& entry : cfg.saved_models) {
        if (entry.name == name && is_runtime_model_provider_enabled(entry.provider)) {
            ModelProfile profile = entry;
            if (profile.provider == "openai" && !profile.stream_timeout_ms.has_value()) {
                profile.stream_timeout_ms = cfg.openai.stream_timeout_ms;
            }
            return profile;
        }
    }
    return std::nullopt;
}

namespace {
constexpr const char* kLastSelectedModelKey = "last_selected_model";
constexpr std::size_t kMaxLastSelectedModelBytes = 512;
} // namespace

std::string read_last_selected_model() {
    const auto state = read_state_json();
    const auto it = state.find(kLastSelectedModelKey);
    if (it == state.end() || !it->is_string()) return {};
    auto name = it->get<std::string>();
    return name.size() <= kMaxLastSelectedModelBytes ? name : std::string{};
}

bool remember_last_selected_model(const std::string& name) {
    if (name.empty() || name.size() > kMaxLastSelectedModelBytes) return false;
    return update_state_json_at({}, [&](nlohmann::json& state) {
        const auto it = state.find(kLastSelectedModelKey);
        if (it != state.end() && it->is_string() && it->get<std::string>() == name) return false;
        state[kLastSelectedModelKey] = name;
        return true;
    }).persisted;
}

std::string last_selected_model_for_new_session(const AppConfig& cfg,
                                                const std::string& remembered) {
    if (!cfg.web_ui.new_session_last_model || remembered.empty()) return {};
    return find_model_by_name(cfg, remembered).has_value() ? remembered : std::string{};
}

nlohmann::json model_state_to_json(const SessionModelState& state) {
    nlohmann::json o;
    o["name"] = state.name;
    o["provider"] = state.provider;
    o["model"] = state.model;
    o["context_window"] = state.context_window;
    o["deleted"] = state.deleted;
    o["models_dev_provider_id"] = state.models_dev_provider_id;
    o["reasoning"] = state.reasoning.has_value()
        ? model_reasoning_options_to_json(*state.reasoning)
        : nlohmann::json(nullptr);
    o["reasoning_effort"] = state.reasoning_effort.has_value()
        ? nlohmann::json(*state.reasoning_effort)
        : nlohmann::json(nullptr);
    return o;
}

int http_status_for_edit_error(SavedModelEditError e) {
    switch (e) {
        case SavedModelEditError::OK: return 200;
        case SavedModelEditError::NOT_FOUND: return 404;
        case SavedModelEditError::NAME_TAKEN:
        case SavedModelEditError::IN_USE_AS_DEFAULT: return 409;
        default: return 400;
    }
}

nlohmann::json profile_to_json(const ModelProfile& entry) {
    return entry_to_json(entry);
}

std::optional<SavedModelDraft> parse_model_draft(const nlohmann::json& body,
                                                  std::string& err) {
    if (!body.is_object()) { err = "body must be a JSON object"; return std::nullopt; }
    SavedModelDraft d;
    auto get_str = [&](const char* key, std::string& out, bool required) {
        if (!body.contains(key)) {
            if (required && err.empty()) {
                err = std::string("missing field '") + key + "'";
            }
            return;
        }
        if (!body[key].is_string()) {
            if (err.empty()) err = std::string("field '") + key + "' must be string";
            return;
        }
        out = body[key].get<std::string>();
    };
    get_str("name", d.name, true);
    get_str("provider", d.provider, true);
    get_str("model", d.model, true);
    get_str("base_url", d.base_url, false);
    d.base_url_supplied = body.contains("base_url");
    get_str("api_key", d.api_key, false);
    d.api_key_supplied = body.contains("api_key");
    if (body.contains("clear_api_key")) {
        if (!body["clear_api_key"].is_boolean()) {
            err = "field 'clear_api_key' must be boolean";
        } else {
            d.clear_api_key = body["clear_api_key"].get<bool>();
        }
    }
    if (body.contains("credential_source_name")) {
        if (!body["credential_source_name"].is_string()) {
            err = "field 'credential_source_name' must be string";
        } else {
            d.credential_source_name =
                body["credential_source_name"].get<std::string>();
        }
    }
    if (body.contains("context_window")) {
        d.context_window_supplied = true;
        if (body["context_window"].is_null()) {
            d.context_window = 0;
        } else if (body["context_window"].is_number_integer()) {
            d.context_window = body["context_window"].get<int>();
        } else {
            err = "field 'context_window' must be integer or null";
        }
    }
    if (body.contains("stream_timeout_ms")) {
        d.stream_timeout_ms_supplied = true;
        if (body["stream_timeout_ms"].is_null()) {
            d.stream_timeout_ms = 0;
        } else if (body["stream_timeout_ms"].is_number_integer()) {
            d.stream_timeout_ms = body["stream_timeout_ms"].get<int>();
        } else {
            err = "field 'stream_timeout_ms' must be integer or null";
        }
    }
    if (body.contains("models_dev_provider_id")) {
        d.models_dev_provider_id_supplied = true;
        if (body["models_dev_provider_id"].is_null()) {
            d.models_dev_provider_id.reset();
        } else if (body["models_dev_provider_id"].is_string()) {
            std::string value = body["models_dev_provider_id"].get<std::string>();
            if (!value.empty()) d.models_dev_provider_id = std::move(value);
        } else {
            err = "field 'models_dev_provider_id' must be string or null";
        }
    }
    if (body.contains("capabilities")) {
        d.capabilities_supplied = true;
        if (!body["capabilities"].is_array()) {
            err = "field 'capabilities' must be an array";
        } else {
            for (const auto& item : body["capabilities"]) {
                if (!item.is_string()) {
                    err = "field 'capabilities' must contain strings";
                    break;
                }
                d.capabilities.push_back(item.get<std::string>());
            }
        }
    }
    if (body.contains("api_protocol")) {
        d.api_protocol_supplied = true;
        if (body["api_protocol"].is_null()) {
            d.api_protocol.reset();
        } else if (body["api_protocol"].is_string()) {
            d.api_protocol = body["api_protocol"].get<std::string>();
        } else {
            err = "field 'api_protocol' must be string or null";
        }
    }
    if (body.contains("endpoint_mode")) {
        d.endpoint_mode_supplied = true;
        if (body["endpoint_mode"].is_null()) {
            d.endpoint_mode.reset();
        } else if (body["endpoint_mode"].is_string()) {
            d.endpoint_mode = body["endpoint_mode"].get<std::string>();
        } else {
            err = "field 'endpoint_mode' must be string or null";
        }
    }
    if (body.contains("max_output_tokens")) {
        d.max_output_tokens_supplied = true;
        if (body["max_output_tokens"].is_null()) {
            d.max_output_tokens = 0;
        } else if (body["max_output_tokens"].is_number_integer()) {
            d.max_output_tokens = body["max_output_tokens"].get<int>();
        } else {
            err = "field 'max_output_tokens' must be integer or null";
        }
    }
    if (body.contains("capabilities_source")) {
        d.capabilities_source_supplied = true;
        if (body["capabilities_source"].is_null()) {
            d.capabilities_source.reset();
        } else if (body["capabilities_source"].is_string()) {
            d.capabilities_source =
                body["capabilities_source"].get<std::string>();
        } else {
            err = "field 'capabilities_source' must be string or null";
        }
    }
    if (body.contains("reasoning")) {
        d.reasoning_supplied = true;
        if (body["reasoning"].is_null()) {
            d.reasoning.reset();
        } else {
            std::string reasoning_error;
            auto reasoning = parse_model_reasoning_options(body["reasoning"],
                                                            reasoning_error);
            if (!reasoning.has_value()) {
                err = "field 'reasoning' is invalid: " + reasoning_error;
            } else {
                d.reasoning = std::move(*reasoning);
            }
        }
    }
    if (body.contains("sampling")) {
        // null / {} 都表示清除;对象整体替换已保存的采样参数。
        d.sampling_supplied = true;
        if (body["sampling"].is_null()) {
            d.sampling.reset();
        } else {
            std::string sampling_error;
            auto sampling = parse_model_sampling_options(body["sampling"],
                                                         sampling_error);
            if (!sampling.has_value()) {
                err = "field 'sampling' is invalid: " + sampling_error;
            } else {
                d.sampling = *sampling;
            }
        }
    }
    if (body.contains("request_headers")) {
        d.request_headers_supplied = true;
        auto parsed = parse_request_headers_json(body["request_headers"],
                                                 "model draft",
                                                 err);
        if (!parsed.has_value()) return std::nullopt;
        d.request_headers = std::move(*parsed);
    }
    if (!err.empty()) return std::nullopt;
    return d;
}

std::optional<ModelProbeRequest> parse_model_probe_request(const nlohmann::json& body,
                                                           std::string& err_code,
                                                           std::string& err) {
    if (!body.is_object()) {
        err_code = "BAD_REQUEST";
        err = "body must be a JSON object";
        return std::nullopt;
    }

    auto string_value = [&](const char* key) -> std::string {
        if (!body.contains(key) || !body[key].is_string()) return {};
        return body[key].get<std::string>();
    };

    ModelProbeRequest request;
    request.catalog_provider_id = string_value("catalog_provider_id");
    request.provider = string_value("provider");
    request.base_url = string_value("base_url");
    request.api_key = string_value("api_key");
    if (body.contains("request_headers")) {
        auto parsed = parse_request_headers_json(body["request_headers"],
                                                 "model probe",
                                                 err);
        if (!parsed.has_value()) {
            err_code = "BAD_REQUEST";
            return std::nullopt;
        }
        request.request_headers = std::move(*parsed);
    }

    if (request.provider.empty()) request.provider = "openai";
    if (request.catalog_provider_id.size() > 256) {
        err_code = "BAD_REQUEST";
        err = "catalog_provider_id is too long";
        return std::nullopt;
    }
    const bool http_provider =
        request.provider == "openai" || request.provider == "anthropic";
    if (!http_provider && request.provider != "copilot" &&
        request.provider != "grok") {
        err_code = "UNKNOWN_PROVIDER";
        err = "model probing currently supports provider=openai, provider=anthropic, "
              "provider=copilot, or provider=grok";
        return std::nullopt;
    }
    if (http_provider && request.base_url.empty()) {
        err_code = "MISSING_BASE_URL";
        err = "base_url is required";
        return std::nullopt;
    }
    if (!request.request_headers.empty()) {
        if (!http_provider) {
            err_code = "INVALID_REQUEST_HEADER";
            err = "request_headers are only supported for provider=openai or "
                  "provider=anthropic";
            return std::nullopt;
        }
        if (!validate_request_headers(request.request_headers, err)) {
            err_code = "INVALID_REQUEST_HEADER";
            return std::nullopt;
        }
    }
    return request;
}

ParsedOpenAiModels parse_openai_models(const nlohmann::json& body) {
    const nlohmann::json* list = nullptr;
    if (body.is_object()) {
        if (body.contains("data") && body["data"].is_array()) {
            list = &body["data"];
        } else if (body.contains("models") && body["models"].is_array()) {
            list = &body["models"];
        }
    } else if (body.is_array()) {
        list = &body;
    }
    if (!list) return {};

    std::set<std::string> unique;
    std::map<std::string, int> context_windows;
    std::map<std::string, std::optional<ModelReasoningOptions>> reasoning;
    for (const auto& item : *list) {
        std::string value;
        if (item.is_string()) {
            value = item.get<std::string>();
        } else if (item.is_object()) {
            for (const char* key : {"id", "model", "name"}) {
                auto it = item.find(key);
                if (it != item.end() && it->is_string()) {
                    value = it->get<std::string>();
                    break;
                }
            }
        }
        if (value.empty()) continue;
        unique.insert(value);
        reasoning[value] = std::nullopt;
        if (item.is_object()) {
            if (const auto declaration = item.find("reasoning");
                declaration != item.end()) {
                reasoning[value] = parse_discovered_reasoning(*declaration);
            }
            int context_window = model_context_window_from_metadata(item);
            if (context_window > 0) context_windows[value] = context_window;
        }
    }
    return {{unique.begin(), unique.end()}, std::move(context_windows),
            std::move(reasoning)};
}

void apply_acemodel_context_fallbacks(ParsedOpenAiModels& parsed) {
    for (const auto& id : parsed.ids) {
        const ModelEntry* model = find_acemodel_catalog_model(id);
        if (!model || !model->context.has_value() || *model->context <= 0) continue;
        if (parsed.context_windows.find(id) == parsed.context_windows.end()) {
            parsed.context_windows[id] = *model->context;
        }
    }
}

std::vector<std::string> parse_openai_model_ids(const nlohmann::json& body) {
    return parse_openai_models(body).ids;
}

} // namespace acecode::web
