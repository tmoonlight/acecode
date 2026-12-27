#include "session_registry.hpp"
#include "memory_runtime.hpp"
#include "agent/agent_loop.hpp"
#include "config/config.hpp"
#include "skills/skill_init.hpp"
#include "skills/skill_registry.hpp"
#include <shared_mutex>

namespace acecode {
SessionPromptConfig SessionRegistry::prompt_config_snapshot() const {
    if (deps_.prompt_config) return deps_.prompt_config();
    auto copy = [&] {
        SessionPromptConfig snapshot;
        if (deps_.memory) snapshot.memory = deps_.memory->service()->config();
        if (deps_.project_instructions_cfg) snapshot.project_instructions = *deps_.project_instructions_cfg;
        if (deps_.custom_instructions_cfg) snapshot.custom_instructions = *deps_.custom_instructions_cfg;
        if (deps_.config) snapshot.git_context = deps_.config->git_context;
        // 画图说明:显示面由宿主声明(daemon = Web,headless 不设),开关每次请求都读,
        // 设置页改了之后下一次请求即生效。
        snapshot.diagram_surface = deps_.diagram_surface;
        if (deps_.config) snapshot.inline_visuals = deps_.config->inline_visuals;
        if (deps_.config) snapshot.vision_subagent_enabled = deps_.config->vision_subagent_enabled;
        // 「下一步」框只有 Web 画,headless 同样经过这里但不受这个开关影响。
        if (deps_.config && deps_.diagram_surface == DiagramSurface::Web) {
            snapshot.next_step_box = deps_.config->web_ui.next_step_box;
        }
        return snapshot;
    };
    if (deps_.config_mutex) {
        std::shared_lock<std::shared_mutex> lock(*deps_.config_mutex);
        return copy();
    }
    return copy(); // Immutable headless/test configuration.
}

AutoReviewModelChoice SessionRegistry::auto_review_model_snapshot() const {
    if (!deps_.config) return {};
    if (deps_.config_mutex) {
        std::shared_lock<std::shared_mutex> lock(*deps_.config_mutex);
        return auto_review_model_choice(*deps_.config);
    }
    return auto_review_model_choice(*deps_.config); // Immutable headless/test configuration.
}

void SessionRegistry::refresh_skill_policy(const AppConfig& config) {
    struct RefreshTarget {
        std::shared_ptr<SessionEntry> entry;
        std::shared_ptr<SkillRegistry> registry;
        std::string cwd;
        std::vector<std::filesystem::path> roots;
        std::optional<std::vector<std::string>> expert_allowed;
    };

    std::vector<RefreshTarget> targets;
    {
        std::lock_guard<std::mutex> lk(mu_);
        targets.reserve(entries_.size());
        for (const auto& [id, entry] : entries_) {
            (void)id;
            if (!entry || !entry->skill_registry) continue;
            targets.push_back({
                entry, entry->skill_registry,
                entry->cwd,
                entry->expert_skill_roots,
                entry->expert_skill_allowlist,
            });
        }
    }

    for (auto& target : targets) {
        initialize_skill_registry(
            *target.registry,
            config,
            target.cwd,
            target.roots,
            target.expert_allowed);
        auto snapshot = target.registry->snapshot();
        enqueue_entry_control(target.entry,
            [expected = std::weak_ptr<SkillRegistry>(target.registry), snapshot = std::move(snapshot)]
            (SessionRegistry&, SessionEntry& active) {
                if (active.skill_registry != expected.lock()) return true;
                active.loop->publish_skill_snapshot(snapshot);
                return true;
            });
    }
}

std::size_t SessionRegistry::refresh_sandbox_config(const SandboxConfig& sandbox) {
    auto snapshot = std::make_shared<SandboxConfig>(sandbox);
    std::vector<std::shared_ptr<SessionEntry>> targets;
    {
        std::lock_guard<std::mutex> lk(mu_);
        targets.reserve(entries_.size());
        for (const auto& [id, entry] : entries_) {
            (void)id;
            if (entry && entry->loop) targets.push_back(entry);
        }
    }
    std::size_t queued = 0;
    for (const auto& entry : targets) {
        const auto receipt = enqueue_entry_control(entry,
            [snapshot](SessionRegistry&, SessionEntry& active) {
                active.loop->set_sandbox_config(*snapshot);
                return true;
            });
        (void)receipt;
        ++queued;
    }
    return queued;
}

std::size_t SessionRegistry::refresh_tool_preamble_config(const ToolPreambleConfig& cfg) {
    std::vector<std::shared_ptr<SessionEntry>> targets;
    {
        std::lock_guard<std::mutex> lk(mu_);
        targets.reserve(entries_.size());
        for (const auto& [id, entry] : entries_) {
            (void)id;
            if (entry && entry->loop) targets.push_back(entry);
        }
    }
    for (const auto& entry : targets) {
        entry->loop->set_tool_preamble_config(cfg);
    }
    return targets.size();
}

} // namespace acecode
