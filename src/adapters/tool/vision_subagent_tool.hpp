#pragma once

#include "config/config.hpp"
#include "llm/llm_provider.hpp"
#include "tool_executor.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <shared_mutex>

namespace acecode {

struct VisionSubagentToolOptions {
    using ProviderFactory =
        std::function<std::shared_ptr<LlmProvider>(const ModelProfile&)>;
    using IndexChooser = std::function<std::size_t(std::size_t)>;

    // With cancellation enabled, factory and its captures may outlive the
    // invocation. Injected factories must own all captured dependencies.
    ProviderFactory provider_factory;
    IndexChooser choose_index;
    // Nullable, borrowed for synchronous snapshots. The daemon owns this lock
    // and its configuration for the lifetime of the tool registry.
    std::shared_mutex* config_mutex = nullptr;
};

ToolImpl create_vision_analyze_tool(
    const AppConfig& config,
    VisionSubagentToolOptions options = {});

} // namespace acecode
