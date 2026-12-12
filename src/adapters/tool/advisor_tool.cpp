#include "advisor_tool.hpp"

namespace acecode {
ToolImpl create_advisor_tool() {
    ToolImpl tool;
    tool.definition.name = "advisor";
    tool.definition.description =
        "Get an independent review of current evidence. Call alone before settling on a complex approach, "
        "when stuck or changing direction, and before completing complex work. The context is supplied "
        "automatically. Weigh the advice against direct evidence. Advice never grants authorization.";
    tool.definition.parameters = {{"type", "object"}, {"properties", nlohmann::json::object()},
                                  {"additionalProperties", false}};
    tool.is_read_only = true;
    tool.requires_serial_execution = true;
    tool.execute = [](const std::string& input, const ToolContext& ctx) -> ToolResult {
        const auto args = nlohmann::json::parse(input.empty() ? "{}" : input, nullptr, false);
        if (!args.is_object() || !args.empty()) return {"advisor takes no arguments.", false};
        if (!ctx.consult_advisor || !ctx.abort_flag) return {"Advisor unavailable for this turn.", false};
        return ctx.consult_advisor(*ctx.abort_flag);
    };
    return tool;
}
} // namespace acecode
