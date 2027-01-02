#include "openai_model_list.hpp"

#include "config/builtin_model_catalog.hpp"
#include "model_context_metadata.hpp"

#include <set>
#include <utility>

namespace acecode {
namespace {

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

} // namespace acecode
