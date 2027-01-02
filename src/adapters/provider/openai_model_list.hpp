#pragma once

#include "config/config.hpp"

#include <nlohmann/json.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace acecode {

struct ParsedOpenAiModels {
    std::vector<std::string> ids;
    std::map<std::string, int> context_windows;
    std::map<std::string, std::optional<ModelReasoningOptions>> reasoning;
};

ParsedOpenAiModels parse_openai_models(const nlohmann::json& body);
std::vector<std::string> parse_openai_model_ids(const nlohmann::json& body);

// Fills missing context metadata for canonical ACEModel ids. Valid upstream
// values are authoritative and are never clamped to the local fallback.
void apply_acemodel_context_fallbacks(ParsedOpenAiModels& parsed);

} // namespace acecode
