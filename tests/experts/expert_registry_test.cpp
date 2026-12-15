#include <gtest/gtest.h>

#include "experts/expert_registry.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "permissions/permissions.hpp"
#include "prompt/system_prompt.hpp"
#include "session_host/session_registry.hpp"
#include "session/session_storage.hpp"
#include "session/request_context_record.hpp"
#include "tool/tool_executor.hpp"
#include "utils/utf8_path.hpp"
#include "skills/skill_command_expander.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace fs = std::filesystem;

TEST(ExpertAvatarIdentity, ReferencedMembersMatchTheirStandaloneExpert) {
    acecode::ExpertDefinition team;
    team.id = "team";
    team.type = acecode::ExpertType::Team;
    team.references_existing_experts = true;
    team.lead_expert_id = "leader";
    acecode::ExpertDefinition worker;
    worker.id = "worker";
    EXPECT_EQ(team.avatar_identity("worker"), worker.avatar_identity());
    EXPECT_EQ(team.avatar_identity(), "expert:leader");
    team.references_existing_experts = false;
    team.lead_agent_id = "leader";
    EXPECT_EQ(team.avatar_identity(), "expert:team/leader");
    EXPECT_EQ(team.avatar_identity("worker"), "expert:team/worker");
}

namespace {

void install_test_provider(
    acecode::SessionEntry& entry,
    std::shared_ptr<acecode::LlmProvider> provider) {
    const auto state = entry.model_binding->state_snapshot();
    entry.model_binding->install_runtime_snapshot(
        std::move(provider), state, entry.model_binding->applied_revision());
}

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() /
               ("acecode_experts_test_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

acecode::ExpertDraft make_agent(std::string id = "reviewer",
                                std::string display = "Code Reviewer") {
    acecode::ExpertDraft draft;
    draft.id = std::move(id);
    draft.display_name = std::move(display);
    draft.profession = "Review specialist";
    draft.description = "Finds correctness and security issues.";
    draft.quick_prompts = {"Review this change"};
    draft.lead = {"lead", "Lead Reviewer", "Reviewer", "Review code carefully."};
    return draft;
}

} // namespace

TEST(ExpertRegistry, SamplingPresetsRoundTripPreserveAndClear) {
    TempDir temp;
    acecode::ExpertRegistry registry(temp.path / "global");
    auto draft = make_agent();
    draft.sampling.temperature = 0.0;
    draft.sampling.min_p = 0.0;
    draft.sampling.top_k = 20;
    std::string error;
    ASSERT_TRUE(registry.create_global(draft, &error)) << error;
    auto found = registry.find(temp.path.string(), draft.id);
    ASSERT_TRUE(found);
    EXPECT_EQ(found->selected_sampling().temperature, 0.0);
    auto detail = acecode::expert_definition_to_json(*found, true);
    detail["lead"] = {{"id", draft.lead.id}, {"instructions", draft.lead.instructions}};
    EXPECT_EQ(detail["sampling"]["min_p"], 0);
    auto round_trip = acecode::ExpertRegistry::draft_from_json(detail, &error);
    ASSERT_TRUE(round_trip) << error;
    EXPECT_EQ(round_trip->sampling.top_k, 20);

    auto old_client = make_agent();
    old_client.description = "Edited by old client";
    ASSERT_TRUE(registry.update_global(draft.id, old_client, &error)) << error;
    found = registry.find(temp.path.string(), draft.id);
    ASSERT_TRUE(found);
    EXPECT_EQ(found->sampling.top_k, 20);

    const auto manifest_path = temp.path / "global" / draft.id / "expert.json";
    for (const auto& clear : {nlohmann::json(nullptr), nlohmann::json::object()}) {
        ASSERT_TRUE(registry.update_global(draft.id, draft, &error)) << error;
        nlohmann::json manifest;
        { std::ifstream input(manifest_path); input >> manifest; }
        manifest["agents"][0]["sampling"] = {{"temperature", 0.6}};
        { std::ofstream output(manifest_path); output << manifest.dump(); }
        found = registry.find(temp.path.string(), draft.id);
        ASSERT_TRUE(found);
        EXPECT_EQ(acecode::expert_definition_to_json(*found, true)["sampling"]["temperature"], 0.6);
        auto payload = detail;
        payload["sampling"] = clear;
        auto parsed = acecode::ExpertRegistry::draft_from_json(payload, &error);
        ASSERT_TRUE(parsed) << error;
        ASSERT_TRUE(registry.update_global(draft.id, *parsed, &error)) << error;
        found = registry.find(temp.path.string(), draft.id);
        ASSERT_TRUE(found);
        EXPECT_TRUE(found->sampling.empty());
        EXPECT_TRUE(found->selected_sampling().empty());
    }
    for (const auto& invalid : {nlohmann::json{{"top_k", 1.5}}, nlohmann::json{{"typo", 0.3}}}) {
        auto payload = detail;
        payload["sampling"] = invalid;
        EXPECT_FALSE(acecode::ExpertRegistry::draft_from_json(payload, &error));
        EXPECT_FALSE(error.empty());
    }
}

// 触发场景:专家编辑器「高级功能」页填写 / 清空自定义指令;旧客户端保存时不带这个字段。
// 期望行为:写进 expert.json 顶层 customInstructions 并读回到 Agent;详情接口返回、
//          列表接口不返回;更新时缺省保留,显式空串清除并删掉键;专家团不能写非空值,
//          但团队主理人和成员各自带着被引用专家的自定义指令。
TEST(ExpertRegistry, CustomInstructionsRoundTripPreserveClearAndProjectIntoTeams) {
    TempDir temp;
    acecode::ExpertRegistry registry(temp.path / "global");
    std::string error;
    auto payload = nlohmann::json{
        {"id", "writer"},
        {"display_name", "Writer"},
        {"instructions", "Write clearly."},
        {"custom_instructions", "Always end with a one-line summary."},
    };
    auto draft = acecode::ExpertRegistry::draft_from_json(payload, &error);
    ASSERT_TRUE(draft) << error;
    ASSERT_TRUE(registry.create_global(*draft, &error)) << error;

    const auto manifest_path = temp.path / "global" / "writer" / "expert.json";
    auto read_manifest = [path = manifest_path]() {
        nlohmann::json manifest;
        std::ifstream input(path);
        input >> manifest;
        return manifest;
    };
    EXPECT_EQ(read_manifest()["customInstructions"], "Always end with a one-line summary.");
    auto found = registry.find(temp.path.string(), "writer");
    ASSERT_TRUE(found);
    ASSERT_NE(found->selected_agent(), nullptr);
    EXPECT_EQ(found->selected_agent()->custom_instructions,
              "Always end with a one-line summary.");
    EXPECT_EQ(acecode::expert_definition_to_json(*found, true)["custom_instructions"],
              "Always end with a one-line summary.");
    EXPECT_FALSE(acecode::expert_definition_to_json(*found, false).contains("custom_instructions"));

    // 旧客户端不带字段:保留原值。
    auto old_client = payload;
    old_client.erase("custom_instructions");
    old_client["description"] = "Edited by old client";
    auto omitted = acecode::ExpertRegistry::draft_from_json(old_client, &error);
    ASSERT_TRUE(omitted) << error;
    EXPECT_FALSE(omitted->custom_instructions_present);
    ASSERT_TRUE(registry.update_global("writer", *omitted, &error)) << error;
    EXPECT_EQ(read_manifest()["customInstructions"], "Always end with a one-line summary.");

    // 团队投影:主理人带着被引用专家的自定义指令。
    ASSERT_TRUE(registry.create_global(make_agent("checker"), &error)) << error;
    acecode::ExpertDraft team;
    team.id = "writing-team";
    team.type = acecode::ExpertType::Team;
    team.display_name = "Writing team";
    team.lead_expert_id = "writer";
    team.member_expert_ids = {"checker"};
    ASSERT_TRUE(registry.create_global(team, &error)) << error;
    const auto team_found = registry.find(temp.path.string(), team.id);
    ASSERT_TRUE(team_found);
    ASSERT_NE(team_found->selected_agent(), nullptr);
    EXPECT_EQ(team_found->selected_agent()->custom_instructions,
              "Always end with a one-line summary.");
    ASSERT_NE(team_found->selected_agent("checker"), nullptr);
    EXPECT_TRUE(team_found->selected_agent("checker")->custom_instructions.empty());
    EXPECT_FALSE(acecode::expert_definition_to_json(*team_found, true)
                     .contains("custom_instructions"));

    // 专家团的请求不能带非空自定义指令。
    auto team_payload = nlohmann::json{
        {"id", "writing-team"}, {"type", "team"}, {"display_name", "Writing team"},
        {"lead_expert_id", "writer"}, {"member_expert_ids", {"checker"}},
        {"custom_instructions", "Team-wide rule"},
    };
    EXPECT_FALSE(acecode::ExpertRegistry::draft_from_json(team_payload, &error));
    team_payload["custom_instructions"] = "";
    EXPECT_TRUE(acecode::ExpertRegistry::draft_from_json(team_payload, &error)) << error;

    // 显式空串:清除并删掉键。
    payload["custom_instructions"] = "  ";
    auto cleared = acecode::ExpertRegistry::draft_from_json(payload, &error);
    ASSERT_TRUE(cleared) << error;
    ASSERT_TRUE(registry.update_global("writer", *cleared, &error)) << error;
    EXPECT_FALSE(read_manifest().contains("customInstructions"));
    found = registry.find(temp.path.string(), "writer");
    ASSERT_TRUE(found);
    EXPECT_TRUE(found->selected_agent()->custom_instructions.empty());

    // 类型不对 / 超过 64 KiB 都拒绝。
    for (const auto& invalid : {nlohmann::json(42),
                                nlohmann::json(std::string(64 * 1024 + 1, 'x'))}) {
        payload["custom_instructions"] = invalid;
        EXPECT_FALSE(acecode::ExpertRegistry::draft_from_json(payload, &error));
        EXPECT_FALSE(error.empty());
    }
}

TEST(ExpertRegistry, TeamProjectsMembersSamplingAndLegacyAgentOverrides) {
    TempDir temp;
    acecode::ExpertRegistry registry(temp.path / "global");
    auto lead = make_agent("coordinator");
    lead.sampling.temperature = 0.2;
    auto member = make_agent("reviewer");
    member.sampling.temperature = 0.4;
    member.sampling.top_k = 20;
    std::string error;
    ASSERT_TRUE(registry.create_global(lead, &error)) << error;
    ASSERT_TRUE(registry.create_global(member, &error)) << error;
    acecode::ExpertDraft team;
    team.id = "sample-team";
    team.type = acecode::ExpertType::Team;
    team.display_name = "Sampling team";
    team.lead_expert_id = lead.id;
    team.member_expert_ids = {member.id};
    team.sampling.top_p = 0.8;
    team.sampling.temperature = 0.9;
    ASSERT_TRUE(registry.create_global(team, &error)) << error;
    const auto found = registry.find(temp.path.string(), team.id);
    ASSERT_TRUE(found);
    EXPECT_EQ(found->selected_sampling().temperature, 0.2);
    EXPECT_EQ(found->selected_sampling(member.id).temperature, 0.4);
    EXPECT_EQ(found->selected_sampling(member.id).top_k, 20);
    EXPECT_EQ(found->selected_sampling(member.id).top_p, 0.8);

    const auto manifest_path = temp.path / "global" / member.id / "expert.json";
    nlohmann::json manifest;
    { std::ifstream input(manifest_path); input >> manifest; }
    manifest["agents"][0]["sampling"] = {{"temperature", 0}};
    { std::ofstream output(manifest_path); output << manifest.dump(); }
    const auto overridden = registry.find(temp.path.string(), team.id);
    ASSERT_TRUE(overridden);
    EXPECT_EQ(overridden->selected_sampling(member.id).temperature, 0);
    EXPECT_EQ(overridden->selected_sampling(member.id).top_k, 20);
}

TEST(ExpertRegistry, CreatesDiscoversUpdatesAndDeletesGlobalExpert) {
    TempDir temp;
    acecode::ExpertRegistry registry(temp.path / "global");
    std::string error;

    auto draft = make_agent();
    ASSERT_TRUE(registry.create_global(draft, &error)) << error;
    ASSERT_FALSE(registry.create_global(draft, &error));

    auto found = registry.find(acecode::path_to_utf8(temp.path), "reviewer");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->display_name, "Code Reviewer");
    EXPECT_EQ(found->source, "global");
    EXPECT_TRUE(found->managed_global);
    ASSERT_NE(found->selected_agent(), nullptr);
    EXPECT_EQ(found->selected_agent()->instructions, "Review code carefully.");

    draft.display_name = "Senior Reviewer";
    ASSERT_TRUE(registry.update_global("reviewer", draft, &error)) << error;
    found = registry.find(acecode::path_to_utf8(temp.path), "reviewer");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->display_name, "Senior Reviewer");

    ASSERT_TRUE(registry.delete_global("reviewer", &error)) << error;
    EXPECT_FALSE(registry.find(acecode::path_to_utf8(temp.path), "reviewer").has_value());
}

TEST(ExpertRegistry, ClosestWorkspaceExpertShadowsGlobalExpert) {
    TempDir temp;
    const fs::path workspace = temp.path / "project" / "nested";
    fs::create_directories(workspace);
    acecode::ExpertRegistry global_writer(temp.path / "global");
    std::string error;
    ASSERT_TRUE(global_writer.create_global(make_agent("reviewer", "Global"), &error)) << error;

    acecode::ExpertRegistry workspace_writer(temp.path / "project" / ".acecode" / "experts");
    ASSERT_TRUE(workspace_writer.create_global(make_agent("reviewer", "Workspace"), &error)) << error;

    acecode::ExpertRegistry registry(temp.path / "global");
    auto found = registry.find(acecode::path_to_utf8(workspace), "reviewer");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->display_name, "Workspace");
    EXPECT_EQ(found->source, "workspace");
    EXPECT_FALSE(found->managed_global);
}

TEST(ExpertRegistry, RejectsEscapedAgentAndSkillPaths) {
    TempDir temp;
    const fs::path root = temp.path / "global";
    const fs::path package = root / "unsafe";
    fs::create_directories(package);
    std::ofstream(temp.path / "outside.md") << "Do unsafe work";
    std::ofstream(package / "expert.json")
        << R"({"name":"unsafe","expertType":"agent","displayName":"Unsafe","agentName":"lead","agents":[{"id":"lead","path":"../../outside.md"}]})";

    acecode::ExpertRegistry registry(root);
    std::vector<acecode::ExpertDiagnostic> diagnostics;
    EXPECT_TRUE(registry.list(acecode::path_to_utf8(temp.path), &diagnostics).empty());
    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_NE(diagnostics.front().message.find("escapes"), std::string::npos);
}

TEST(ExpertRegistry, TeamReferencesExistingExpertsWithoutCopyingDefinitions) {
    TempDir temp;
    acecode::ExpertRegistry registry(temp.path / "global");
    std::string error;
    ASSERT_TRUE(registry.create_global(make_agent("reviewer", "Reviewer"), &error)) << error;
    auto tester = make_agent("tester", "Tester");
    tester.profession = "QA";
    tester.lead.profession = "QA";
    tester.lead.instructions = "Test the implementation.";
    ASSERT_TRUE(registry.create_global(tester, &error)) << error;

    acecode::ExpertDraft team;
    team.id = "delivery-team";
    team.type = acecode::ExpertType::Team;
    team.display_name = "Delivery Team";
    team.description = "Ship reliable changes.";
    team.lead_expert_id = "reviewer";
    team.member_expert_ids = {"tester"};
    ASSERT_TRUE(registry.create_global(team, &error)) << error;

    auto found = registry.find(acecode::path_to_utf8(temp.path), "delivery-team");
    ASSERT_TRUE(found.has_value());
    EXPECT_TRUE(found->references_existing_experts);
    EXPECT_EQ(found->lead_expert_id, "reviewer");
    EXPECT_EQ(found->member_expert_ids, std::vector<std::string>({"tester"}));
    EXPECT_TRUE(found->is_declared_member("tester"));
    EXPECT_FALSE(found->is_declared_member("intruder"));
    ASSERT_NE(found->selected_agent(), nullptr);
    EXPECT_EQ(found->selected_agent()->display_name, "Reviewer");
    ASSERT_NE(found->selected_agent("tester"), nullptr);
    EXPECT_EQ(found->selected_agent("tester")->profession, "QA");
    EXPECT_EQ(found->selected_agent("tester")->instructions,
              "Test the implementation.");

    const fs::path team_package =
        temp.path / "global" / "delivery-team";
    std::ifstream manifest_input(team_package / "expert.json");
    auto manifest = nlohmann::json::parse(manifest_input);
    manifest_input.close();
    EXPECT_FALSE(manifest.contains("agents"));
    EXPECT_EQ(manifest["teamInfo"]["leadExpert"], "reviewer");
    EXPECT_EQ(manifest["teamInfo"]["memberExperts"][0], "tester");
    manifest["teamInfo"]["future_extension"] = {
        {"nested", "preserve-team-data"},
    };
    const std::string team_idle_gif = "GIF89a\x01\x00\x01\x00team-idle";
    std::ofstream(team_package / "idle.gif", std::ios::binary)
        << team_idle_gif;
    manifest["stateAvatars"] = {{"idle", "idle.gif"}};
    std::ofstream(team_package / "expert.json") << manifest.dump(2) << '\n';

    found = registry.find(acecode::path_to_utf8(temp.path), "delivery-team");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->state_avatar_refs.at("idle"), "idle.gif");

    const fs::path stale_agents =
        temp.path / "global" / "delivery-team" / "agents";
    fs::create_directories(stale_agents);
    std::ofstream(stale_agents / "legacy-copy.md") << "Legacy member copy.";
    team.description = "Updated without copied member documents.";
    ASSERT_TRUE(registry.update_global("delivery-team", team, &error)) << error;
    EXPECT_TRUE(fs::exists(stale_agents));
    std::ifstream updated_team_input(team_package / "expert.json");
    const auto updated_team = nlohmann::json::parse(updated_team_input);
    EXPECT_EQ(updated_team["teamInfo"]["future_extension"]["nested"],
              "preserve-team-data");
    EXPECT_EQ(updated_team["stateAvatars"]["idle"], "idle.gif");
    {
        std::ifstream idle_input(team_package / "idle.gif", std::ios::binary);
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(idle_input),
                              std::istreambuf_iterator<char>()),
                  team_idle_gif);
    }

    tester.display_name = "Senior Tester";
    tester.lead.instructions = "Run the current acceptance plan.";
    ASSERT_TRUE(registry.update_global("tester", tester, &error)) << error;
    found = registry.find(acecode::path_to_utf8(temp.path), "delivery-team");
    ASSERT_TRUE(found.has_value());
    ASSERT_NE(found->selected_agent("tester"), nullptr);
    EXPECT_EQ(found->selected_agent("tester")->display_name, "Senior Tester");
    EXPECT_EQ(found->selected_agent("tester")->instructions,
              "Run the current acceptance plan.");
}

TEST(ExpertRegistry, ReferencedTeamKeepsEachExpertsOwnSkillRoots) {
    TempDir temp;
    const fs::path global_root = temp.path / "global";
    acecode::ExpertRegistry registry(global_root);
    std::string error;
    auto reviewer = make_agent("reviewer", "Reviewer");
    reviewer.capabilities.skills =
        std::vector<std::string>{"review-skill"};
    reviewer.capabilities.mcp_servers =
        std::vector<std::string>{"review-mcp"};
    reviewer.capabilities.tools =
        std::vector<std::string>{"file_read"};
    ASSERT_TRUE(registry.create_global(reviewer, &error)) << error;
    auto tester = make_agent("tester", "Tester");
    tester.capabilities.skills =
        std::vector<std::string>{"test-skill"};
    tester.capabilities.mcp_servers =
        std::vector<std::string>{"test-mcp"};
    tester.capabilities.tools =
        std::vector<std::string>{"file_write"};
    ASSERT_TRUE(registry.create_global(tester, &error)) << error;

    for (const std::string& id : {"reviewer", "tester"}) {
        const fs::path package = global_root / id;
        fs::create_directories(package / "skills");
        const std::string skill_name =
            id == "reviewer" ? "review-skill" : "test-skill";
        fs::create_directories(package / "skills" / skill_name);
        std::ofstream(package / "skills" / skill_name / "SKILL.md")
            << "---\nname: " << skill_name
            << "\ndescription: Team member skill\n---\n";
        std::ifstream input(package / "expert.json");
        auto manifest = nlohmann::json::parse(input);
        input.close();
        manifest["skills"] = nlohmann::json::array({"skills"});
        std::ofstream(package / "expert.json") << manifest.dump(2) << '\n';
    }

    acecode::ExpertDraft team;
    team.id = "delivery-team";
    team.type = acecode::ExpertType::Team;
    team.display_name = "Delivery Team";
    team.lead_expert_id = "reviewer";
    team.member_expert_ids = {"tester"};
    ASSERT_TRUE(registry.create_global(team, &error)) << error;

    const auto found =
        registry.find(acecode::path_to_utf8(temp.path), "delivery-team");
    ASSERT_TRUE(found.has_value());
    const auto lead_roots = found->selected_skill_roots();
    const auto member_roots = found->selected_skill_roots("tester");
    ASSERT_EQ(lead_roots.size(), 1u);
    ASSERT_EQ(member_roots.size(), 1u);
    EXPECT_EQ(lead_roots.front(),
              fs::weakly_canonical(global_root / "reviewer" / "skills"));
    EXPECT_EQ(member_roots.front(),
              fs::weakly_canonical(global_root / "tester" / "skills"));

    const auto lead_scopes = found->selected_capabilities();
    const auto member_scopes = found->selected_capabilities("tester");
    ASSERT_TRUE(lead_scopes.tools.has_value());
    ASSERT_TRUE(member_scopes.tools.has_value());
    EXPECT_EQ(*lead_scopes.tools,
              std::vector<std::string>({"file_read"}));
    EXPECT_EQ(*member_scopes.tools,
              std::vector<std::string>({"file_write"}));
    EXPECT_EQ(*lead_scopes.mcp_servers,
              std::vector<std::string>({"review-mcp"}));
    EXPECT_EQ(*member_scopes.mcp_servers,
              std::vector<std::string>({"test-mcp"}));

    acecode::AppConfig cfg;
    cfg.skills.reuse_opencode = false;
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor =
        [] { return std::shared_ptr<acecode::LlmProvider>{}; };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(temp.path);
    deps.config = &cfg;
    deps.expert_registry = &registry;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions lead_options;
    lead_options.cwd = acecode::path_to_utf8(temp.path);
    lead_options.expert_id = "delivery-team";
    const std::string lead_id = sessions.create(lead_options);
    auto lead_entry = sessions.acquire(lead_id);
    ASSERT_NE(lead_entry, nullptr);
    ASSERT_TRUE(lead_entry->tool_capability_policy.builtin_tools.has_value());
    EXPECT_TRUE(lead_entry->tool_capability_policy.builtin_tools->count(
                    "file_read") != 0);
    EXPECT_TRUE(lead_entry->tool_capability_policy.mcp_servers->count(
                    "review-mcp") != 0);
    ASSERT_NE(lead_entry->skill_registry, nullptr);
    EXPECT_TRUE(lead_entry->skill_registry->find("review-skill").has_value());
    EXPECT_FALSE(lead_entry->skill_registry->find("test-skill").has_value());

    auto member_options = lead_options;
    member_options.expert_member_id = "tester";
    const std::string member_id = sessions.create(member_options);
    auto member_entry = sessions.acquire(member_id);
    ASSERT_NE(member_entry, nullptr);
    ASSERT_TRUE(
        member_entry->tool_capability_policy.builtin_tools.has_value());
    EXPECT_TRUE(member_entry->tool_capability_policy.builtin_tools->count(
                    "file_write") != 0);
    EXPECT_FALSE(member_entry->tool_capability_policy.builtin_tools->count(
                     "file_read") != 0);
    EXPECT_TRUE(member_entry->tool_capability_policy.mcp_servers->count(
                    "test-mcp") != 0);
    ASSERT_NE(member_entry->skill_registry, nullptr);
    EXPECT_TRUE(member_entry->skill_registry->find("test-skill").has_value());
    EXPECT_FALSE(
        member_entry->skill_registry->find("review-skill").has_value());

    sessions.destroy(lead_id);
    sessions.destroy(member_id);
}

TEST(ExpertRegistry, RejectsMissingSelfNestedAndOutOfScopeTeamReferences) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    const fs::path other_workspace = temp.path / "other";
    fs::create_directories(workspace);
    fs::create_directories(other_workspace);
    acecode::ExpertRegistry registry(temp.path / "global");
    std::string error;

    ASSERT_TRUE(registry.create_global(make_agent("reviewer", "Reviewer"), &error)) << error;
    acecode::ExpertDraft missing;
    missing.id = "missing-team";
    missing.type = acecode::ExpertType::Team;
    missing.display_name = "Missing Team";
    missing.lead_expert_id = "reviewer";
    missing.member_expert_ids = {"not-installed"};
    EXPECT_FALSE(registry.create_global(missing, &error));

    auto self = missing;
    self.id = "self-team";
    self.display_name = "Self Team";
    self.lead_expert_id = "self-team";
    self.member_expert_ids = {"reviewer"};
    EXPECT_FALSE(registry.create_global(self, &error));

    acecode::ExpertRegistry workspace_writer(workspace / ".acecode" / "experts");
    ASSERT_TRUE(workspace_writer.create_global(
        make_agent("workspace-tester", "Workspace Tester"), &error)) << error;
    acecode::ExpertDraft scoped;
    scoped.id = "scoped-team";
    scoped.type = acecode::ExpertType::Team;
    scoped.display_name = "Scoped Team";
    scoped.lead_expert_id = "reviewer";
    scoped.member_expert_ids = {"workspace-tester"};
    ASSERT_TRUE(registry.create_global(scoped, &error,
                                      acecode::path_to_utf8(workspace))) << error;
    EXPECT_TRUE(registry.find(acecode::path_to_utf8(workspace),
                              "scoped-team").has_value());
    EXPECT_FALSE(registry.find(acecode::path_to_utf8(other_workspace),
                               "scoped-team").has_value());

    ASSERT_TRUE(registry.create_global(
        make_agent("global-tester", "Global Tester"), &error)) << error;
    acecode::ExpertDraft base_team;
    base_team.id = "base-team";
    base_team.type = acecode::ExpertType::Team;
    base_team.display_name = "Base Team";
    base_team.lead_expert_id = "reviewer";
    base_team.member_expert_ids = {"global-tester"};
    ASSERT_TRUE(registry.create_global(base_team, &error)) << error;

    acecode::ExpertDraft nested = base_team;
    nested.id = "nested-team";
    nested.display_name = "Nested Team";
    nested.lead_expert_id = "base-team";
    EXPECT_FALSE(registry.create_global(nested, &error));
}

TEST(ExpertRegistry, DraftJsonRejectsInvalidIdentifiersAndToolFieldsDoNotMatter) {
    std::string error;
    auto invalid = acecode::ExpertRegistry::draft_from_json({
        {"id", "../bad"},
        {"display_name", "Bad"},
        {"instructions", "Bad instructions"},
    }, &error);
    EXPECT_FALSE(invalid.has_value());

    auto valid = acecode::ExpertRegistry::draft_from_json({
        {"id", "safe"},
        {"display_name", "Safe"},
        {"instructions", "Act safely."},
        {"tools", nlohmann::json::array({"shell", "admin"})},
    }, &error);
    ASSERT_TRUE(valid.has_value()) << error;
    EXPECT_EQ(valid->lead.instructions, "Act safely.");

    auto states = acecode::ExpertRegistry::draft_from_json({
        {"id", "stateful"},
        {"display_name", "Stateful"},
        {"instructions", "Use state images safely."},
        {"state_avatars", {
            {"working", "avatars/working.gif"},
            {"idle", "avatars/idle.png"},
        }},
    }, &error);
    ASSERT_TRUE(states.has_value()) << error;
    EXPECT_TRUE(states->state_avatars_present);
    EXPECT_EQ(states->state_avatars.at("working"),
              "avatars/working.gif");
    EXPECT_EQ(states->state_avatars.at("idle"), "avatars/idle.png");

    auto explicit_empty = acecode::ExpertRegistry::draft_from_json({
        {"id", "clear-states"},
        {"display_name", "Clear States"},
        {"instructions", "Clear state images safely."},
        {"stateAvatars", nlohmann::json::object()},
    }, &error);
    ASSERT_TRUE(explicit_empty.has_value()) << error;
    EXPECT_TRUE(explicit_empty->state_avatars_present);
    EXPECT_TRUE(explicit_empty->state_avatars.empty());

    for (const auto& invalid_states : std::vector<nlohmann::json>{
             {{"future", "avatars/future.png"}},
             {{"working", 42}},
             {{"working", "../outside.png"}},
             {{"working", "avatars/working.svg"}},
         }) {
        auto invalid_state = acecode::ExpertRegistry::draft_from_json({
            {"id", "invalid-state"},
            {"display_name", "Invalid State"},
            {"instructions", "Reject invalid state images."},
            {"state_avatars", invalid_states},
        }, &error);
        EXPECT_FALSE(invalid_state.has_value()) << invalid_states.dump();
    }
}

TEST(ExpertRegistry, NormalizesMetadataAndPreservesOptionalCapabilityStates) {
    std::string error;
    auto draft = acecode::ExpertRegistry::draft_from_json({
        {"id", "unicode-expert"},
        {"display_name", "研发专家"},
        {"author", "吴八哥"},
        {"profession", "开发"},
        {"description", "处理复杂研发任务"},
        {"instructions", "严格验证每一项改动。"},
        {"tags", nlohmann::json::array({" 开发 ", "", "OPC-一人公司", "开发"})},
        {"expertise", nlohmann::json::array({"系统架构", " 高级开发 ", "系统架构"})},
        {"quick_prompts", nlohmann::json::array({"审查当前改动", " ", "审查当前改动"})},
        {"capabilities", {
            {"skills", nlohmann::json::array()},
            {"mcp_servers", nlohmann::json::array({" github ", "missing", "github"})},
            {"tools", nlohmann::json::array({"file_read", "AskUserQuestion"})},
        }},
    }, &error);
    ASSERT_TRUE(draft.has_value()) << error;
    EXPECT_EQ(draft->tags,
              std::vector<std::string>({"开发", "OPC-一人公司"}));
    EXPECT_EQ(draft->expertise,
              std::vector<std::string>({"系统架构", "高级开发"}));
    EXPECT_EQ(draft->quick_prompts,
              std::vector<std::string>({"审查当前改动"}));
    ASSERT_TRUE(draft->capabilities.skills.has_value());
    EXPECT_TRUE(draft->capabilities.skills->empty());
    ASSERT_TRUE(draft->capabilities.mcp_servers.has_value());
    EXPECT_EQ(*draft->capabilities.mcp_servers,
              std::vector<std::string>({"github", "missing"}));
    ASSERT_TRUE(draft->capabilities.tools.has_value());
    EXPECT_EQ(*draft->capabilities.tools,
              std::vector<std::string>({"file_read", "AskUserQuestion"}));

    TempDir temp;
    acecode::ExpertRegistry registry(temp.path / "global");
    ASSERT_TRUE(registry.create_global(*draft, &error)) << error;
    auto found = registry.find(acecode::path_to_utf8(temp.path),
                               "unicode-expert");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->tags, draft->tags);
    EXPECT_EQ(found->expertise, draft->expertise);
    ASSERT_TRUE(found->capabilities.skills.has_value());
    EXPECT_TRUE(found->capabilities.skills->empty());
    ASSERT_TRUE(found->capabilities.mcp_servers.has_value());
    EXPECT_EQ(*found->capabilities.mcp_servers,
              std::vector<std::string>({"github", "missing"}));
    EXPECT_FALSE(found->created_at.empty());
    EXPECT_FALSE(found->updated_at.empty());

    const auto dto = acecode::expert_definition_to_json(*found, true);
    EXPECT_FALSE(dto.contains("author"));
    EXPECT_EQ(dto["capabilities"]["skills"], nlohmann::json::array());
    EXPECT_EQ(dto["capabilities"]["mcp_servers"][1], "missing");
    EXPECT_FALSE(dto.contains("package_root"));
    EXPECT_FALSE(dto.contains("skill_roots"));
}

TEST(ExpertRegistry, UpdateMergesManagedFieldsWithoutLosingPackageData) {
    TempDir temp;
    const fs::path global_root = temp.path / "global";
    acecode::ExpertRegistry registry(global_root);
    std::string error;

    auto initial = make_agent("preserved", "Original");
    initial.capabilities_present = true;
    initial.capabilities.skills =
        std::vector<std::string>{"frontend-design", "missing-skill"};
    initial.capabilities.mcp_servers =
        std::vector<std::string>{"github"};
    initial.capabilities.tools =
        std::vector<std::string>{"file_read"};
    ASSERT_TRUE(registry.create_global(initial, &error)) << error;

    const fs::path package = global_root / "preserved";
    fs::create_directories(package / "skills" / "bundled");
    fs::create_directories(package / "resources");
    std::ofstream(package / "skills" / "bundled" / "SKILL.md")
        << "---\nname: bundled\n---\nBundled skill.\n";
    std::ofstream(package / "resources" / "guide.txt") << "keep me";
    std::ofstream(package / "avatar.svg") << "<svg/>";

    std::ifstream input(package / "expert.json");
    auto manifest = nlohmann::json::parse(input);
    input.close();
    const std::string created_at =
        manifest.value("created_at", std::string{});
    manifest["avatar"] = "avatar.svg";
    manifest["skills"] = nlohmann::json::array({"skills"});
    manifest["author"] = "Legacy author";
    manifest["x-forward-compatible"] = {
        {"nested", true},
    };
    manifest["capabilities"]["future_scope"] =
        nlohmann::json::array({"keep"});
    fs::create_directories(package / "custom");
    fs::rename(package / "agents" / "lead.md",
               package / "custom" / "reviewer.md");
    manifest["agents"][0]["path"] = "custom/reviewer.md";
    manifest["agents"][0]["future_agent_data"] = {
        {"nested", "keep-agent-data"},
    };
    std::ofstream(package / "expert.json") << manifest.dump(2) << '\n';

    auto inherit_update = initial;
    inherit_update.description = "Only the description changed.";
    inherit_update.capabilities = {};
    inherit_update.capabilities_present = false;
    ASSERT_TRUE(registry.update_global("preserved", inherit_update, &error))
        << error;

    std::ifstream preserved_input(package / "expert.json");
    auto preserved = nlohmann::json::parse(preserved_input);
    preserved_input.close();
    EXPECT_EQ(preserved["avatar"], "avatar.svg");
    EXPECT_EQ(preserved["skills"], nlohmann::json::array({"skills"}));
    EXPECT_FALSE(preserved.contains("author"));
    EXPECT_TRUE(preserved["x-forward-compatible"]["nested"]);
    EXPECT_FALSE(preserved["capabilities"].contains("skills"));
    EXPECT_FALSE(preserved["capabilities"].contains("mcp_servers"));
    EXPECT_FALSE(preserved["capabilities"].contains("tools"));
    EXPECT_EQ(preserved["capabilities"]["future_scope"][0], "keep");
    EXPECT_EQ(preserved["agents"][0]["path"], "custom/reviewer.md");
    EXPECT_EQ(
        preserved["agents"][0]["future_agent_data"]["nested"],
        "keep-agent-data");
    EXPECT_EQ(preserved["created_at"], created_at);
    EXPECT_NE(preserved["updated_at"].get<std::string>(), std::string{});
    EXPECT_EQ(preserved["displayDescription"],
              "Only the description changed.");
    EXPECT_TRUE(fs::is_regular_file(package / "avatar.svg"));
    EXPECT_TRUE(fs::is_regular_file(package / "resources" / "guide.txt"));
    EXPECT_TRUE(fs::is_regular_file(
        package / "skills" / "bundled" / "SKILL.md"));
    EXPECT_TRUE(fs::is_regular_file(package / "custom" / "reviewer.md"));
    EXPECT_FALSE(fs::exists(package / "agents" / "lead.md"));

    auto explicit_scope_update = inherit_update;
    explicit_scope_update.capabilities_present = true;
    explicit_scope_update.capabilities.skills =
        std::vector<std::string>{};
    explicit_scope_update.capabilities.tools =
        std::vector<std::string>{"file_read", "missing-tool"};
    ASSERT_TRUE(registry.update_global("preserved", explicit_scope_update,
                                       &error)) << error;

    auto found =
        registry.find(acecode::path_to_utf8(temp.path), "preserved");
    ASSERT_TRUE(found.has_value());
    ASSERT_TRUE(found->capabilities.skills.has_value());
    EXPECT_TRUE(found->capabilities.skills->empty());
    EXPECT_FALSE(found->capabilities.mcp_servers.has_value());
    ASSERT_TRUE(found->capabilities.tools.has_value());
    EXPECT_EQ(*found->capabilities.tools,
              std::vector<std::string>({"file_read", "missing-tool"}));

    std::ifstream scoped_input(package / "expert.json");
    const auto scoped = nlohmann::json::parse(scoped_input);
    EXPECT_FALSE(scoped["capabilities"].contains("mcp_servers"));
    EXPECT_EQ(scoped["capabilities"]["future_scope"][0], "keep");
}

TEST(ExpertRegistry, StateAvatarsRoundTripAndExplicitUpdatesPreservePackageData) {
    TempDir temp;
    const fs::path global_root = temp.path / "global";
    acecode::ExpertRegistry registry(global_root);
    std::string error;
    auto initial = make_agent("stateful", "Stateful");
    ASSERT_TRUE(registry.create_global(initial, &error)) << error;

    const fs::path package = global_root / "stateful";
    fs::create_directories(package / "avatars");
    const std::string gif_bytes = "GIF89a\x01\x00\x01\x00animated";
    std::ofstream(package / "avatars" / "working.gif", std::ios::binary)
        << gif_bytes;
    std::ofstream(package / "avatars" / "attention.png", std::ios::binary)
        << "\x89PNG\r\n\x1a\nattention";
    std::ofstream(package / "avatars" / "idle.png", std::ios::binary)
        << "\x89PNG\r\n\x1a\nidle";
    std::ofstream(package / "avatars" / "future.bin", std::ios::binary)
        << "future";
    {
        std::ifstream input(package / "expert.json");
        auto manifest = nlohmann::json::parse(input);
        manifest["stateAvatars"] = {
            {"working", "avatars/working.gif"},
            {"needs_attention", "avatars/attention.png"},
            {"idle", "avatars/idle.png"},
            {"future_state", "avatars/future.bin"},
        };
        std::ofstream(package / "expert.json") << manifest.dump(2) << '\n';
    }

    auto found = registry.find(acecode::path_to_utf8(temp.path), "stateful");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->state_avatar_refs.at("working"),
              "avatars/working.gif");
    EXPECT_TRUE(fs::is_regular_file(
        acecode::path_from_utf8(found->state_avatar_paths.at("working"))));
    const auto detail = acecode::expert_definition_to_json(*found, true);
    EXPECT_EQ(detail["state_avatars"]["needs_attention"],
              "avatars/attention.png");
    EXPECT_EQ(detail.dump().find(acecode::path_to_utf8(package)),
              std::string::npos);

    auto omitted = initial;
    omitted.description = "State references are preserved.";
    ASSERT_FALSE(omitted.state_avatars_present);
    ASSERT_TRUE(registry.update_global("stateful", omitted, &error)) << error;
    {
        std::ifstream input(package / "expert.json");
        const auto manifest = nlohmann::json::parse(input);
        EXPECT_EQ(manifest["stateAvatars"]["working"],
                  "avatars/working.gif");
        EXPECT_EQ(manifest["stateAvatars"]["future_state"],
                  "avatars/future.bin");
    }
    {
        std::ifstream preserved_gif(package / "avatars" / "working.gif",
                                    std::ios::binary);
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(preserved_gif),
                              std::istreambuf_iterator<char>()),
                  gif_bytes);
    }

    auto authoritative = omitted;
    authoritative.state_avatars_present = true;
    authoritative.state_avatars = {
        {"working", "avatars/working.gif"},
        {"idle", "avatars/idle.png"},
    };
    ASSERT_TRUE(registry.update_global("stateful", authoritative, &error))
        << error;
    {
        std::ifstream input(package / "expert.json");
        const auto manifest = nlohmann::json::parse(input);
        EXPECT_FALSE(manifest["stateAvatars"].contains("needs_attention"));
        EXPECT_EQ(manifest["stateAvatars"]["future_state"],
                  "avatars/future.bin");
    }

    auto clear = omitted;
    clear.state_avatars_present = true;
    clear.state_avatars.clear();
    ASSERT_TRUE(registry.update_global("stateful", clear, &error)) << error;
    {
        std::ifstream input(package / "expert.json");
        const auto manifest = nlohmann::json::parse(input);
        ASSERT_TRUE(manifest["stateAvatars"].is_object());
        EXPECT_EQ(manifest["stateAvatars"].size(), 1u);
        EXPECT_EQ(manifest["stateAvatars"]["future_state"],
                  "avatars/future.bin");
    }
    EXPECT_TRUE(fs::is_regular_file(package / "avatars" / "working.gif"));
    EXPECT_TRUE(fs::is_regular_file(package / "avatars" / "attention.png"));
    EXPECT_TRUE(fs::is_regular_file(package / "avatars" / "idle.png"));

    auto invalid_update = omitted;
    invalid_update.display_name = "Must Roll Back";
    invalid_update.state_avatars_present = true;
    invalid_update.state_avatars = {{"working", "avatars/missing.png"}};
    EXPECT_FALSE(registry.update_global("stateful", invalid_update, &error));
    found = registry.find(acecode::path_to_utf8(temp.path), "stateful");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->display_name, "Stateful");
    EXPECT_TRUE(found->state_avatar_refs.empty());
}

TEST(ExpertRegistry, RejectsUnsafeOrUnsupportedConfiguredStateAvatars) {
    TempDir temp;
    const fs::path root = temp.path / "global";
    acecode::ExpertRegistry registry(root);
    std::string error;
    ASSERT_TRUE(registry.create_global(make_agent("unsafe-state", "Unsafe"),
                                       &error)) << error;
    const fs::path package = root / "unsafe-state";
    std::ofstream(temp.path / "outside.png", std::ios::binary) << "outside";
    std::ofstream(package / "state.svg", std::ios::binary) << "<svg/>";

    auto set_states = [&](const nlohmann::json& value) {
        std::ifstream input(package / "expert.json");
        auto manifest = nlohmann::json::parse(input);
        input.close();
        manifest["stateAvatars"] = value;
        std::ofstream(package / "expert.json") << manifest.dump(2) << '\n';
    };
    auto diagnostic_for = [&]() {
        std::vector<acecode::ExpertDiagnostic> diagnostics;
        const auto experts =
            registry.list(acecode::path_to_utf8(temp.path), &diagnostics);
        EXPECT_TRUE(experts.empty());
        EXPECT_EQ(diagnostics.size(), 1u);
        return diagnostics.empty() ? std::string{} : diagnostics.front().message;
    };

    set_states({{"working", "../../outside.png"}});
    EXPECT_NE(diagnostic_for().find("escapes"), std::string::npos);
    set_states({{"working", "avatars/missing.png"}});
    EXPECT_NE(diagnostic_for().find("does not exist"), std::string::npos);
    set_states({{"working", "state.svg"}});
    EXPECT_NE(diagnostic_for().find("unsupported"), std::string::npos);
    {
        std::ofstream oversized(package / "oversized.gif", std::ios::binary);
        oversized.seekp(
            static_cast<std::streamoff>(acecode::kMaxExpertAvatarBytes));
        oversized.put('\0');
    }
    set_states({{"working", "oversized.gif"}});
    EXPECT_NE(diagnostic_for().find("size limit"), std::string::npos);

    set_states({{"future_state", "future.bin"}});
    auto found = registry.find(acecode::path_to_utf8(temp.path), "unsafe-state");
    ASSERT_TRUE(found.has_value());
    EXPECT_TRUE(found->state_avatar_refs.empty());
}

TEST(ExpertRegistry, RecoversMissingTargetFromDurableBackupTransaction) {
    TempDir temp;
    const fs::path global_root = temp.path / "global";
    acecode::ExpertRegistry registry(global_root);
    std::string error;
    ASSERT_TRUE(registry.create_global(
        make_agent("recoverable", "Committed"), &error)) << error;

    const fs::path target = global_root / "recoverable";
    const fs::path staging = global_root / ".recoverable.staging";
    const fs::path backup = global_root / ".recoverable.backup";
    const fs::path marker =
        global_root / ".recoverable.transaction.json";
    fs::copy(target, staging, fs::copy_options::recursive);
    {
        std::ifstream input(staging / "expert.json");
        auto staged_manifest = nlohmann::json::parse(input);
        input.close();
        staged_manifest["displayName"] = "Uncommitted";
        std::ofstream(staging / "expert.json")
            << staged_manifest.dump(2) << '\n';
    }
    fs::rename(target, backup);
    std::ofstream(marker) << nlohmann::json{
        {"id", "recoverable"},
        {"operation", "update"},
        {"phase", "backup_moved"},
    }.dump(2);

    auto recovered = registry.find(
        acecode::path_to_utf8(temp.path), "recoverable");
    ASSERT_TRUE(recovered.has_value());
    EXPECT_EQ(recovered->display_name, "Committed");
    EXPECT_TRUE(fs::is_directory(target));
    EXPECT_FALSE(fs::exists(staging));
    EXPECT_FALSE(fs::exists(backup));
    EXPECT_FALSE(fs::exists(marker));
}

TEST(ExpertRegistry, RejectsDraftsThatCannotRoundTrip) {
    TempDir temp;
    acecode::ExpertRegistry registry(temp.path / "global");
    std::string error;

    auto blank_instructions = make_agent("blank-instructions", "Blank Instructions");
    blank_instructions.lead.instructions = " \n\t ";
    EXPECT_FALSE(registry.create_global(blank_instructions, &error));
    EXPECT_FALSE(fs::exists(temp.path / "global" / "blank-instructions"));

    auto oversized_metadata = make_agent("oversized-metadata", "Oversized Metadata");
    oversized_metadata.lead.display_name = std::string(513, 'x');
    EXPECT_FALSE(registry.create_global(oversized_metadata, &error));
    EXPECT_FALSE(fs::exists(temp.path / "global" / "oversized-metadata"));

    auto invalid_utf8 = make_agent("invalid-utf8", "Invalid UTF-8");
    invalid_utf8.lead.instructions = std::string(1, static_cast<char>(0xC3));
    EXPECT_FALSE(registry.create_global(invalid_utf8, &error));
    EXPECT_FALSE(fs::exists(temp.path / "global" / "invalid-utf8"));
}

TEST(ExpertRegistry, SessionCreationBindsKnownExpertAndRejectsUnknownExpert) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    ASSERT_TRUE(experts.create_global(make_agent(), &error)) << error;

    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [] { return std::shared_ptr<acecode::LlmProvider>{}; };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    options.expert_id = "reviewer";
    const std::string id = sessions.create(options);
    auto entry = sessions.acquire(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(entry->expert.has_value());
    EXPECT_EQ(entry->expert_id, "reviewer");
    EXPECT_FALSE(entry->expert_missing);
    ASSERT_NE(entry->loop, nullptr);

    options.expert_id = "missing";
    EXPECT_THROW(sessions.create(options), std::invalid_argument);
    sessions.destroy(id);
}

TEST(ExpertRegistry, ResumedMissingOrCorruptExpertBindingsFailClosed) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(
        workspace / ".acecode" / "skills" / "ambient-skill");
    std::ofstream(
        workspace / ".acecode" / "skills" / "ambient-skill" / "SKILL.md")
        << "---\nname: ambient-skill\ndescription: Must stay hidden\n---\n";

    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    ASSERT_TRUE(experts.create_global(
        make_agent("reviewer", "Reviewer"), &error)) << error;
    ASSERT_TRUE(experts.create_global(
        make_agent("tester", "Tester"), &error)) << error;
    acecode::ExpertDraft team;
    team.id = "delivery-team";
    team.type = acecode::ExpertType::Team;
    team.display_name = "Delivery Team";
    team.lead_expert_id = "reviewer";
    team.member_expert_ids = {"tester"};
    ASSERT_TRUE(experts.create_global(team, &error)) << error;

    auto persist_binding = [&](const std::string& id,
                               const std::string& expert_id,
                               const std::string& member_id) {
        acecode::SessionManager sm;
        sm.start_session(
            acecode::path_to_utf8(workspace), "test-provider",
            "test-model", id);
        sm.set_expert_binding(expert_id, member_id);
        acecode::ChatMessage message;
        message.role = "user";
        message.content = "persist binding";
        sm.on_message(message);
        sm.finalize();
    };
    const std::string missing_id = "20260726-010101-a001";
    const std::string invalid_member_id = "20260726-010102-a002";
    persist_binding(missing_id, "removed-expert", {});
    persist_binding(invalid_member_id, "delivery-team", "not-a-member");

    acecode::AppConfig cfg;
    cfg.skills.reuse_opencode = false;
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor =
        [] { return std::shared_ptr<acecode::LlmProvider>{}; };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.config = &cfg;
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    for (const std::string& id : {missing_id, invalid_member_id}) {
        ASSERT_TRUE(sessions.resume(id));
        auto entry = sessions.acquire(id);
        ASSERT_NE(entry, nullptr);
        EXPECT_TRUE(entry->expert_missing);
        EXPECT_FALSE(entry->expert.has_value());
        ASSERT_TRUE(
            entry->tool_capability_policy.builtin_tools.has_value());
        EXPECT_TRUE(
            entry->tool_capability_policy.builtin_tools->empty());
        ASSERT_TRUE(
            entry->tool_capability_policy.mcp_servers.has_value());
        EXPECT_TRUE(
            entry->tool_capability_policy.mcp_servers->empty());
        ASSERT_NE(entry->skill_registry, nullptr);
        EXPECT_TRUE(entry->skill_registry->list().empty());
        EXPECT_FALSE(
            entry->skill_registry->find("ambient-skill").has_value());
    }

    sessions.destroy(missing_id);
    sessions.destroy(invalid_member_id);
    fs::remove_all(acecode::SessionStorage::get_project_dir(
        acecode::path_to_utf8(workspace)));
}

TEST(ExpertRegistry, ActiveSessionSkillPolicyRefreshesPromptListViewAndSlash) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    const fs::path skill_dir =
        workspace / ".acecode" / "skills" / "toggle-skill";
    fs::create_directories(skill_dir);
    std::ofstream(skill_dir / "SKILL.md")
        << "---\nname: toggle-skill\ndescription: Toggle me\n---\n\n"
        << "Use the toggled workflow.\n";

    acecode::AppConfig cfg;
    cfg.skills.reuse_opencode = false;
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor =
        [] { return std::shared_ptr<acecode::LlmProvider>{}; };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.config = &cfg;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    const std::string id = sessions.create(options);
    auto before = sessions.skill_registry_snapshot(id);
    ASSERT_NE(before, nullptr);
    EXPECT_TRUE(before->find("toggle-skill").has_value());
    EXPECT_FALSE(before->list().empty());
    EXPECT_NE(
        acecode::build_skills_index_context_prompt(
            before.get(), 128000, true, true)
            .content.find("toggle-skill"),
        std::string::npos);
    EXPECT_TRUE(acecode::web::try_expand_skill_command(
                    "/toggle-skill run", *before)
                    .expanded);

    cfg.skills.disabled.push_back("toggle-skill");
    sessions.refresh_skill_policy(cfg);

    auto after = sessions.skill_registry_snapshot(id);
    ASSERT_EQ(after, before);
    EXPECT_FALSE(after->find("toggle-skill").has_value());
    const auto after_list = after->list();
    EXPECT_TRUE(std::none_of(
        after_list.begin(), after_list.end(),
        [](const acecode::SkillMetadata& skill) {
            return skill.name == "toggle-skill";
        }));
    EXPECT_EQ(
        acecode::build_skills_index_context_prompt(
            after.get(), 128000, true, true)
            .content.find("toggle-skill"),
        std::string::npos);
    EXPECT_FALSE(acecode::web::try_expand_skill_command(
                     "/toggle-skill run", *after)
                     .expanded);

    sessions.destroy(id);
    fs::remove_all(acecode::SessionStorage::get_project_dir(
        acecode::path_to_utf8(workspace)));
}

TEST(ExpertRegistry, ActiveSessionSwitchQueuesAndPersistsExpertBinding) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    ASSERT_TRUE(experts.create_global(make_agent("reviewer", "Reviewer"), &error))
        << error;
    ASSERT_TRUE(experts.create_global(make_agent("writer", "Writer"), &error))
        << error;

    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [] { return std::shared_ptr<acecode::LlmProvider>{}; };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    options.expert_id = "reviewer";
    const std::string id = sessions.create(options);
    auto entry = sessions.acquire(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    entry->sm->set_input_draft("persist expert switch");

    auto switched = sessions.switch_expert(
        id, "writer", std::string("replacement draft"));
    ASSERT_EQ(switched.status, acecode::ExpertSwitchStatus::Accepted);
    ASSERT_TRUE(switched.expert.has_value());
    EXPECT_EQ(switched.expert->id, "writer");
    EXPECT_GT(switched.control_sequence, 0u);
    EXPECT_EQ(switched.pending, !switched.applied);
    EXPECT_EQ(switched.busy,
              switched.pending &&
                  switched.effective_boundary == "next_turn");
    EXPECT_TRUE(switched.draft_text_present);
    EXPECT_EQ(switched.draft_text, "replacement draft");

    bool applied = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto active = sessions.list_active();
        if (active.size() == 1 && active.front().expert_id == "writer") {
            applied = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(applied);
    EXPECT_EQ(entry->sm->current_expert_id(), "writer");
    EXPECT_EQ(entry->sm->current_input_draft(), "replacement draft");

    const std::string project_dir =
        acecode::SessionStorage::get_project_dir(acecode::path_to_utf8(workspace));
    const auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(project_dir, id));
    EXPECT_EQ(meta.expert_id, "writer");
    EXPECT_EQ(meta.input_draft, "replacement draft");

    auto missing = sessions.switch_expert(
        id, "missing", std::string("must not apply"));
    EXPECT_EQ(missing.status, acecode::ExpertSwitchStatus::UnknownExpert);
    EXPECT_EQ(entry->sm->current_expert_id(), "writer");
    EXPECT_EQ(entry->sm->current_input_draft(), "replacement draft");

    auto unchanged = sessions.switch_expert(id, "reviewer");
    EXPECT_EQ(unchanged.status, acecode::ExpertSwitchStatus::Accepted);
    const auto unchanged_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (entry->sm->current_expert_id() != "reviewer" &&
           std::chrono::steady_clock::now() < unchanged_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(entry->sm->current_input_draft(), "replacement draft");
    sessions.destroy(id);
}

TEST(ExpertRegistry, DetachClearsOnlyPersistedBindingAndRetainsLiveExpertState) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    auto reviewer = make_agent("reviewer", "Reviewer");
    reviewer.capabilities.tools =
        std::vector<std::string>{"file_read"};
    reviewer.capabilities.mcp_servers =
        std::vector<std::string>{"disabled-runtime"};
    ASSERT_TRUE(experts.create_global(reviewer, &error)) << error;

    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [] {
        return std::shared_ptr<acecode::LlmProvider>{};
    };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    options.expert_id = "reviewer";
    const std::string id = sessions.create(options);
    auto entry = sessions.acquire(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(entry->expert.has_value());
    entry->sm->set_input_draft("keep this draft");

    const auto* retained_expert = &*entry->expert;
    const auto retained_skills = entry->skill_registry;
    const auto retained_policy = entry->tool_capability_policy;
    const auto detached = sessions.detach_expert(id);
    ASSERT_EQ(detached.status, acecode::ExpertDetachStatus::Detached);
    EXPECT_TRUE(detached.context_retained);
    EXPECT_TRUE(entry->expert_id.empty());
    EXPECT_TRUE(entry->expert_member_id.empty());
    EXPECT_FALSE(entry->expert_missing);
    ASSERT_TRUE(entry->expert.has_value());
    EXPECT_EQ(&*entry->expert, retained_expert);
    EXPECT_EQ(entry->expert->id, "reviewer");
    EXPECT_EQ(entry->skill_registry, retained_skills);
    EXPECT_EQ(entry->tool_capability_policy.builtin_tools,
              retained_policy.builtin_tools);
    EXPECT_EQ(entry->tool_capability_policy.mcp_servers,
              retained_policy.mcp_servers);
    EXPECT_TRUE(entry->sm->current_expert_id().empty());
    EXPECT_EQ(entry->sm->current_input_draft(), "keep this draft");

    const std::string project_dir =
        acecode::SessionStorage::get_project_dir(
            acecode::path_to_utf8(workspace));
    const auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(project_dir, id));
    EXPECT_TRUE(meta.expert_id.empty());
    EXPECT_EQ(meta.input_draft, "keep this draft");
    EXPECT_EQ(sessions.detach_expert("missing").status,
              acecode::ExpertDetachStatus::UnknownSession);

    sessions.destroy(id);
}

TEST(ExpertRegistry, DetachSupersedesExpertSwitchQueuedBehindBusyTurn) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    ASSERT_TRUE(experts.create_global(
        make_agent("reviewer", "Reviewer"), &error)) << error;
    ASSERT_TRUE(experts.create_global(
        make_agent("writer", "Writer"), &error)) << error;

    auto provider = std::make_shared<acecode_test::StubLlmProvider>();
    provider->set_latency_ms(300);
    provider->push_text("complete");
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [provider] {
        return std::static_pointer_cast<acecode::LlmProvider>(provider);
    };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    options.expert_id = "reviewer";
    const std::string id = sessions.create(options);
    auto entry = sessions.acquire(id);
    ASSERT_NE(entry, nullptr);
    entry->sm->set_input_draft("unchanged");
    entry->loop->submit("keep the current turn");
    const auto started_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((!entry->loop->is_busy() || provider->turn_count() < 1) &&
           std::chrono::steady_clock::now() < started_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(entry->loop->is_busy());

    const auto switched = sessions.switch_expert(id, "writer");
    ASSERT_EQ(switched.status, acecode::ExpertSwitchStatus::Accepted);
    ASSERT_TRUE(switched.pending);
    const auto detached = sessions.detach_expert(id);
    ASSERT_EQ(detached.status, acecode::ExpertDetachStatus::Detached);

    const auto done_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (entry->loop->is_busy() &&
           std::chrono::steady_clock::now() < done_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(entry->loop->is_busy());
    EXPECT_TRUE(entry->expert_id.empty());
    EXPECT_TRUE(entry->sm->current_expert_id().empty());
    ASSERT_TRUE(entry->expert.has_value());
    EXPECT_EQ(entry->expert->id, "reviewer");
    EXPECT_EQ(entry->sm->current_input_draft(), "unchanged");

    sessions.destroy(id);
}

TEST(ExpertRegistry, IdleSwitchPersistenceFailureDoesNotClaimApplied) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    ASSERT_TRUE(experts.create_global(
        make_agent("reviewer", "Reviewer"), &error)) << error;
    ASSERT_TRUE(experts.create_global(
        make_agent("writer", "Writer"), &error)) << error;

    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [] {
        return std::shared_ptr<acecode::LlmProvider>{};
    };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    options.expert_id = "reviewer";
    const std::string id = sessions.create(options);
    auto entry = sessions.acquire(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    entry->sm->set_input_draft("reviewer draft");

    const std::string project_dir =
        acecode::SessionStorage::get_project_dir(
            acecode::path_to_utf8(workspace));
    const fs::path meta_path = acecode::path_from_utf8(
        acecode::SessionStorage::meta_path(project_dir, id));
    ASSERT_TRUE(fs::is_regular_file(meta_path));
    ASSERT_TRUE(fs::remove(meta_path));
    ASSERT_TRUE(fs::create_directory(meta_path));

    const auto switched = sessions.switch_expert(
        id, "writer", std::string("writer draft"));
    EXPECT_EQ(switched.status, acecode::ExpertSwitchStatus::Failed);
    EXPECT_FALSE(switched.applied);
    EXPECT_FALSE(switched.expert.has_value());
    EXPECT_EQ(entry->expert_id, "reviewer");
    EXPECT_EQ(entry->sm->current_expert_id(), "reviewer");
    EXPECT_EQ(entry->sm->current_input_draft(), "reviewer draft");

    ASSERT_GT(fs::remove_all(meta_path), 0u);
    sessions.destroy(id);
    fs::remove_all(project_dir);
}

TEST(ExpertRegistry, ExplicitExpertMcpScopeOverridesGlobalDefaults) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    auto reviewer = make_agent("reviewer", "Reviewer");
    reviewer.capabilities.mcp_servers =
        std::vector<std::string>{"expert-only"};
    ASSERT_TRUE(experts.create_global(reviewer, &error)) << error;

    acecode::AppConfig cfg;
    cfg.mcp_servers["expert-only"].disabled = true;
    cfg.mcp_servers["global-default"].disabled = false;
    cfg.mcp_servers["future-default"].disabled = true;
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [] {
        return std::shared_ptr<acecode::LlmProvider>{};
    };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.config = &cfg;
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions ordinary_options;
    ordinary_options.cwd = acecode::path_to_utf8(workspace);
    const std::string ordinary_id = sessions.create(ordinary_options);
    auto ordinary = sessions.acquire(ordinary_id);
    ASSERT_NE(ordinary, nullptr);
    ASSERT_TRUE(ordinary->tool_capability_policy.mcp_servers.has_value());
    EXPECT_EQ(*ordinary->tool_capability_policy.mcp_servers,
              std::unordered_set<std::string>({"global-default"}));

    acecode::SessionOptions expert_options = ordinary_options;
    expert_options.expert_id = "reviewer";
    const std::string expert_id = sessions.create(expert_options);
    auto expert = sessions.acquire(expert_id);
    ASSERT_NE(expert, nullptr);
    ASSERT_TRUE(expert->tool_capability_policy.mcp_servers.has_value());
    EXPECT_EQ(*expert->tool_capability_policy.mcp_servers,
              std::unordered_set<std::string>({"expert-only"}));
    EXPECT_TRUE(sessions.expert_requires_mcp_server("expert-only"));
    EXPECT_FALSE(sessions.expert_requires_mcp_server("global-default"));

    cfg.mcp_servers["global-default"].disabled = true;
    cfg.mcp_servers["future-default"].disabled = false;
    sessions.refresh_mcp_policy(cfg);
    ASSERT_TRUE(ordinary->tool_capability_policy.mcp_servers.has_value());
    EXPECT_EQ(*ordinary->tool_capability_policy.mcp_servers,
              std::unordered_set<std::string>({"future-default"}));
    ASSERT_TRUE(expert->tool_capability_policy.mcp_servers.has_value());
    EXPECT_EQ(*expert->tool_capability_policy.mcp_servers,
              std::unordered_set<std::string>({"expert-only"}));

    sessions.destroy(expert_id);
    sessions.destroy(ordinary_id);
}

TEST(ExpertRegistry,
     BusySwitchChangesPromptSkillsAndToolScopesAtOneQueueBoundary) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    auto write_skill = [&](const std::string& name) {
        const fs::path root =
            workspace / ".acecode" / "skills" / name;
        fs::create_directories(root);
        std::ofstream(root / "SKILL.md")
            << "---\nname: " << name
            << "\ndescription: " << name << " description\n---\n";
    };
    write_skill("review-skill");
    write_skill("write-skill");

    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    auto reviewer = make_agent("reviewer", "Reviewer");
    reviewer.capabilities.skills =
        std::vector<std::string>{"review-skill"};
    reviewer.capabilities.mcp_servers =
        std::vector<std::string>{"review-mcp"};
    reviewer.capabilities.tools =
        std::vector<std::string>{
            "file_read",
            "skill_view",
            "skills_list",
        };
    ASSERT_TRUE(experts.create_global(reviewer, &error)) << error;
    auto writer = make_agent("writer", "Writer");
    writer.lead.instructions = "Write the requested implementation.";
    writer.capabilities.skills =
        std::vector<std::string>{"write-skill"};
    writer.capabilities.mcp_servers =
        std::vector<std::string>{"write-mcp"};
    writer.capabilities.tools =
        std::vector<std::string>{
            "file_write",
            "skill_view",
            "skills_list",
        };
    ASSERT_TRUE(experts.create_global(writer, &error)) << error;

    std::atomic<int> tool_calls{0};
    acecode::ToolExecutor tools;
    auto register_tool = [&](std::string name, acecode::ToolSource source,
                             std::string owner, bool read_only) {
        acecode::ToolImpl tool;
        tool.definition.name = std::move(name);
        tool.definition.description = "scope probe";
        tool.definition.parameters = nlohmann::json::object();
        tool.source = source;
        tool.source_owner = std::move(owner);
        tool.is_read_only = read_only;
        tool.execute = [&](const std::string&, const acecode::ToolContext&) {
            ++tool_calls;
            return acecode::ToolResult{"ok", true};
        };
        tools.register_tool(tool);
    };
    register_tool("file_read", acecode::ToolSource::Builtin, {}, true);
    register_tool("file_write", acecode::ToolSource::Builtin, {}, false);
    register_tool("skill_view", acecode::ToolSource::Builtin, {}, true);
    register_tool("skills_list", acecode::ToolSource::Builtin, {}, true);
    register_tool("mcp_review_probe", acecode::ToolSource::Mcp,
                  "review-mcp", true);
    register_tool("mcp_write_probe", acecode::ToolSource::Mcp,
                  "write-mcp", true);

    auto provider =
        std::make_shared<acecode_test::StubLlmProvider>();
    provider->set_latency_ms(250);
    provider->push_text("first complete");
    provider->push_text("second complete");

    acecode::AppConfig cfg;
    cfg.skills.reuse_opencode = false;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [provider] {
        return std::static_pointer_cast<acecode::LlmProvider>(provider);
    };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.config = &cfg;
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    options.expert_id = "reviewer";
    const std::string id = sessions.create(options);
    auto entry = sessions.acquire(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->loop, nullptr);
    ASSERT_NE(entry->model_binding, nullptr);
    entry->sm->set_input_draft("reviewer draft");
    install_test_provider(*entry, provider);

    entry->loop->submit("review first");
    const auto first_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (provider->turn_count() < 1 &&
           std::chrono::steady_clock::now() < first_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_GE(provider->turn_count(), 1);
    ASSERT_TRUE(entry->loop->is_busy());

    const auto switched = sessions.switch_expert(
        id, "writer", std::string("writer draft"));
    ASSERT_EQ(switched.status, acecode::ExpertSwitchStatus::Accepted);
    EXPECT_TRUE(switched.busy);
    EXPECT_TRUE(switched.pending);
    EXPECT_FALSE(switched.applied);
    EXPECT_EQ(switched.effective_boundary, "next_turn");
    EXPECT_GT(switched.control_sequence, 0u);
    EXPECT_EQ(entry->expert_id, "reviewer");
    EXPECT_EQ(entry->sm->current_input_draft(), "reviewer draft");

    // The control task is enqueued before this chat task, so the next request
    // must see all writer contexts together.
    entry->loop->submit("write second");
    const auto done_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((provider->turn_count() < 2 || entry->loop->is_busy()) &&
           std::chrono::steady_clock::now() < done_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_GE(provider->turn_count(), 2);
    ASSERT_FALSE(entry->loop->is_busy());

    auto tool_names = [](const std::vector<acecode::ToolDef>& defs) {
        std::vector<std::string> result;
        for (const auto& def : defs) result.push_back(def.name);
        return result;
    };
    EXPECT_EQ(tool_names(provider->tools_for_turn(0)),
              std::vector<std::string>({
                  "file_read",
                  "mcp_review_probe",
                  "skill_view",
                  "skills_list",
              }));
    EXPECT_EQ(tool_names(provider->tools_for_turn(1)),
              std::vector<std::string>({
                  "file_write",
                  "mcp_write_probe",
                  "skill_view",
                  "skills_list",
              }));

    auto request_text = [](const std::vector<acecode::ChatMessage>& messages) {
        std::string result;
        for (const auto& message : messages) {
            result += message.content;
            result.push_back('\n');
        }
        return result;
    };
    const auto first_messages = provider->messages_for_turn(0);
    const auto second_messages = provider->messages_for_turn(1);
    const std::string first_request = request_text(first_messages);
    const std::string second_request = request_text(second_messages);
    EXPECT_NE(first_request.find("Review code carefully."),
              std::string::npos);
    EXPECT_NE(first_request.find("review-skill"), std::string::npos);
    EXPECT_EQ(first_request.find("write-skill"), std::string::npos);
    EXPECT_NE(second_request.find("Write the requested implementation."),
              std::string::npos);
    EXPECT_NE(second_request.find("write-skill"), std::string::npos);

    // Explicit tool-policy changes rebuild the first system message. Frozen
    // skills, persisted context and conversation entries remain unchanged;
    // replacement expert sections are appended at the queued boundary.
    ASSERT_FALSE(first_messages.empty());
    ASSERT_GT(second_messages.size(), first_messages.size());
    EXPECT_EQ(first_messages.front().role, "system");
    EXPECT_EQ(second_messages.front().role, "system");
    for (std::size_t i = 1; i < first_messages.size(); ++i) {
        EXPECT_EQ(second_messages[i].role, first_messages[i].role) << i;
        EXPECT_EQ(second_messages[i].content, first_messages[i].content) << i;
        EXPECT_EQ(second_messages[i].content_parts, first_messages[i].content_parts) << i;
    }
    const auto updated = std::find_if(
        second_messages.begin() + first_messages.size(), second_messages.end(),
        [](const acecode::ChatMessage& message) {
            return acecode::is_request_context_record(message) &&
                message.subtype == acecode::kRequestContextUpdate &&
                message.metadata.contains("context_state") &&
                message.metadata["context_state"].contains("session") &&
                message.metadata["context_state"].contains("skills");
        });
    ASSERT_NE(updated, second_messages.end());
    const auto& updated_state = updated->metadata["context_state"];
    const auto updated_session = updated_state["session"].get<std::string>();
    const auto updated_skills = updated_state["skills"].get<std::string>();
    EXPECT_NE(updated_session.find("Write the requested implementation."), std::string::npos);
    EXPECT_EQ(updated_session.find("Review code carefully."), std::string::npos);
    EXPECT_NE(updated_skills.find("write-skill"), std::string::npos);
    EXPECT_EQ(updated_skills.find("review-skill"), std::string::npos);

    EXPECT_EQ(entry->expert_id, "writer");
    EXPECT_EQ(entry->sm->current_input_draft(), "writer draft");
    ASSERT_NE(entry->skill_registry, nullptr);
    EXPECT_TRUE(entry->skill_registry->find("write-skill").has_value());
    EXPECT_FALSE(entry->skill_registry->find("review-skill").has_value());
    ASSERT_TRUE(entry->tool_capability_policy.builtin_tools.has_value());
    EXPECT_TRUE(entry->tool_capability_policy.builtin_tools->count(
                    "file_write") != 0);
    EXPECT_FALSE(entry->tool_capability_policy.builtin_tools->count(
                     "file_read") != 0);
    EXPECT_EQ(tool_calls.load(), 0);

    sessions.destroy(id);
}

TEST(ExpertRegistry, QueueReceiptSeesSubmittedTurnBeforeBusyFlag) {
    TempDir temp;
    const fs::path workspace = temp.path / "workspace";
    fs::create_directories(workspace);
    acecode::ExpertRegistry experts(temp.path / "global");
    std::string error;
    ASSERT_TRUE(experts.create_global(
        make_agent("reviewer", "Reviewer"), &error)) << error;
    ASSERT_TRUE(experts.create_global(
        make_agent("writer", "Writer"), &error)) << error;

    auto provider = std::make_shared<acecode_test::StubLlmProvider>();
    provider->set_latency_ms(300);
    provider->push_text("done");
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistryDeps deps;
    deps.provider_accessor = [provider] {
        return std::static_pointer_cast<acecode::LlmProvider>(provider);
    };
    deps.tools = &tools;
    deps.cwd = acecode::path_to_utf8(workspace);
    deps.expert_registry = &experts;
    deps.template_permissions = &permissions;
    acecode::SessionRegistry sessions(std::move(deps));

    acecode::SessionOptions options;
    options.cwd = acecode::path_to_utf8(workspace);
    options.expert_id = "reviewer";
    const std::string id = sessions.create(options);
    auto entry = sessions.acquire(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->loop, nullptr);
    install_test_provider(*entry, provider);

    entry->loop->submit("queued turn");
    const auto switched = sessions.switch_expert(id, "writer");
    ASSERT_EQ(switched.status, acecode::ExpertSwitchStatus::Accepted);
    EXPECT_TRUE(switched.pending);
    EXPECT_TRUE(switched.busy);
    EXPECT_FALSE(switched.applied);
    EXPECT_EQ(switched.effective_boundary, "next_turn");

    const auto applied_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (entry->expert_id != "writer" &&
           std::chrono::steady_clock::now() < applied_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(entry->expert_id, "writer");

    std::atomic<bool> control_ran{false};
    const auto receipt = entry->loop->enqueue_control(
        [&] {
            control_ran.store(true, std::memory_order_release);
            return true;
        });
    EXPECT_TRUE(receipt.accepted);
    EXPECT_GT(receipt.sequence, switched.control_sequence);
    const auto receipt_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!receipt.applied() &&
           std::chrono::steady_clock::now() < receipt_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(receipt.applied());
    EXPECT_TRUE(control_ran.load(std::memory_order_acquire));

    const auto rejected_receipt =
        entry->loop->enqueue_control([] { return false; });
    ASSERT_TRUE(rejected_receipt.accepted);
    EXPECT_TRUE(
        rejected_receipt.wait_for_completion(std::chrono::seconds(2)));
    EXPECT_TRUE(rejected_receipt.completed());
    EXPECT_FALSE(rejected_receipt.succeeded());
    EXPECT_FALSE(rejected_receipt.applied());

    sessions.destroy(id);
}
