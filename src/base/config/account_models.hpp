#pragma once

#include "config.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace acecode {

// The models of the signed-in ACECode account (AppConfig::desktop_catalog) are
// never written to config.json. It may still name one as the default, which
// then waits until the account is there.

std::string account_model_name(std::int64_t account, const std::string& model);
bool is_account_model_name(const std::string& name);

// How a list shows a model: "aurora (ACECode)", "local (openai/llama-3)".
std::string model_label(const ModelProfile& profile);

// Everything a session can use: the configured models, then those of the account.
std::vector<ModelProfile> available_models(const AppConfig& config);

// The same as one configuration, for code that looks models up by name.
AppConfig with_account_models(AppConfig config);

} // namespace acecode
