#pragma once

#include "config/config.hpp"
#include "prompt/diagram_guidance.hpp"
#include <functional>
#include <optional>

namespace acecode {

// Missing configuration keeps the legacy unconfigured-service behavior.
// A provider returns one value, never pointers into a mutable AppConfig.
struct SessionPromptConfig {
    std::optional<std::string> system_prompt_override;
    std::optional<MemoryConfig> memory;
    std::optional<ProjectInstructionsConfig> project_instructions;
    std::optional<CustomInstructionsConfig> custom_instructions;
    std::optional<GitContextConfig> git_context;
    // 画图说明的显示面(daemon worker = Web,TUI = Terminal,headless 留 None)与
    // 「可视化图表」开关快照;缺省 = 不加画图说明。见 prompt/diagram_guidance.hpp。
    DiagramSurface diagram_surface = DiagramSurface::None;
    std::optional<InlineVisualsConfig> inline_visuals;
    // 设置 > 常规 > 对话「任务结束时询问下一步」(web_ui.next_step_box)。只有画「下一步」框的
    // 宿主(daemon)按配置设置;TUI / headless 没有框,保持 true。
    bool next_step_box = true;
    bool vision_subagent_enabled = kDefaultVisionSubagentEnabled;
};
using PromptConfigProvider = std::function<SessionPromptConfig()>;

} // namespace acecode
