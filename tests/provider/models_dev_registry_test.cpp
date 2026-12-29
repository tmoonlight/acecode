// 覆盖 src/provider/models_dev_registry.{hpp,cpp}：
// - validate_registry_schema 的最小校验语义（顶层 object + 至少一个 provider 含 models）
// - 压缩存放：整份与单个厂商都原样还原，厂商 id 大小写不敏感，展开的整份不常驻
// - initialize_registry/reload_registry_from_disk：user_override > bundled > empty
// - 损坏 JSON 不抛异常并降级到 empty 源

#include <gtest/gtest.h>

#include "provider/models_dev_archive.hpp"
#include "provider/models_dev_catalog_cache.hpp"
#include "provider/models_dev_registry.hpp"
#include "provider/models_dev_paths.hpp"
#include "config/config.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
void set_env(const char* k, const char* v) { _putenv_s(k, v ? v : ""); }
#else
void set_env(const char* k, const char* v) {
    if (v) ::setenv(k, v, 1);
    else ::unsetenv(k);
}
#endif

fs::path tmp_dir(const std::string& tag) {
    auto p = fs::temp_directory_path() / ("acecode_reg_" + tag);
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

void write_file(const fs::path& p, const std::string& contents) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << contents;
}

const char* kMinimalRegistry =
    R"({"anthropic":{"id":"anthropic","name":"Anthropic","models":{"claude":{"id":"claude","limit":{"context":200000}}}}})";

} // namespace

// 场景：合法注册表（顶层 object + 至少一个 provider 有非空 models）。
TEST(ModelsDevRegistry, ValidateAcceptsObjectWithModels) {
    auto j = nlohmann::json::parse(kMinimalRegistry);
    EXPECT_TRUE(acecode::validate_registry_schema(j));
}

// 场景：顶层数组、空对象、provider 无 models 字段 → 全部判为非法。
TEST(ModelsDevRegistry, ValidateRejectsBadShapes) {
    EXPECT_FALSE(acecode::validate_registry_schema(nlohmann::json::array()));
    EXPECT_FALSE(acecode::validate_registry_schema(nlohmann::json::object()));
    auto no_models = nlohmann::json::parse(R"({"x":{"name":"foo"}})");
    EXPECT_FALSE(acecode::validate_registry_schema(no_models));
    auto empty_models = nlohmann::json::parse(R"({"x":{"models":{}}})");
    EXPECT_FALSE(acecode::validate_registry_schema(empty_models));
}

// 场景：压缩存放再取出来与原来一样，包括中文、数组形式的 models 和不是对象的条目。
TEST(ModelsDevRegistry, ArchiveKeepsEveryEntry) {
    auto j = nlohmann::json::parse(kMinimalRegistry);
    j["中文"] = {{"name", "智谱 \"GLM\""}, {"models", nlohmann::json::array({{{"id", "glm"}, {"cost", 0.25}}})}};
    j["padding"] = nlohmann::json::array({1, 2, 3});
    const acecode::ModelsDevArchive archive(j);
    EXPECT_EQ(archive.all(), j);
    EXPECT_EQ(archive.provider("中文"), j["中文"]);
    EXPECT_FALSE(archive.provider("padding").has_value());
    EXPECT_EQ(acecode::ModelsDevArchive().all(), nlohmann::json::object());
}

// 场景：按厂商取时忽略大小写差异。
TEST(ModelsDevRegistry, ArchiveFindsProviderCaseInsensitively) {
    const auto j = nlohmann::json::parse(kMinimalRegistry);
    const acecode::ModelsDevArchive archive(j);
    EXPECT_EQ(archive.provider("ANTHROPIC"), j["anthropic"]);
    EXPECT_EQ(archive.provider("Anthropic"), j["anthropic"]);
    EXPECT_FALSE(archive.provider("openai").has_value());
    EXPECT_FALSE(archive.provider("").has_value());
}

// 场景：展开后的整份目录要四十多兆，没人用着就必须释放；同时用着的人共用一份。
TEST(ModelsDevRegistry, ExpandedRegistryIsNotKept) {
    auto seed = tmp_dir("not_kept");
    write_file(seed / "api.json", kMinimalRegistry);
    set_env("ACECODE_MODELS_DEV_DIR", seed.string().c_str());
    acecode::initialize_registry(acecode::AppConfig{}, "");
    auto first = acecode::current_registry();
    EXPECT_EQ(acecode::current_registry().get(), first.get());
    const std::weak_ptr<const nlohmann::json> watched = first;
    first.reset();
    EXPECT_TRUE(watched.expired());

    const auto generation = acecode::current_registry_generation();
    EXPECT_EQ(acecode::all_providers().size(), 1u);
    EXPECT_EQ(acecode::current_registry_snapshot().generation, generation);
    EXPECT_EQ(acecode::current_provider_entry("anthropic")->at("name"), "Anthropic");
    acecode::initialize_registry(acecode::AppConfig{}, "");
    EXPECT_GT(acecode::current_registry_generation(), generation);
    set_env("ACECODE_MODELS_DEV_DIR", nullptr);
}

// 场景：initialize_registry 命中 user_override 时跳过 bundled。
TEST(ModelsDevRegistry, UserOverrideBeatsBundled) {
    auto override_dir = tmp_dir("override");
    auto override_path = override_dir / "custom.json";
    write_file(override_path, R"({"openai":{"id":"openai","models":{"gpt":{"id":"gpt","limit":{"context":4096}}}}})");

    auto seed = tmp_dir("seed");
    write_file(seed / "api.json", kMinimalRegistry);

    set_env("ACECODE_MODELS_DEV_DIR", seed.string().c_str());

    acecode::AppConfig cfg;
    cfg.models_dev.user_override_path = override_path.string();
    acecode::initialize_registry(cfg, "");

    auto reg = acecode::current_registry();
    ASSERT_TRUE(reg);
    EXPECT_TRUE(reg->contains("openai"));
    EXPECT_FALSE(reg->contains("anthropic"));
    EXPECT_EQ(acecode::current_registry_source().kind,
              acecode::RegistrySource::Kind::UserOverride);

    // cleanup so other tests start fresh
    set_env("ACECODE_MODELS_DEV_DIR", nullptr);
}

// 场景：user_override 不存在时回退到 bundled，并设置正确的 RegistrySource。
TEST(ModelsDevRegistry, FallsBackToBundled) {
    auto seed = tmp_dir("seed_only");
    write_file(seed / "api.json", kMinimalRegistry);
    write_file(seed / "MANIFEST.json", R"({"upstream_commit":"abc"})");
    set_env("ACECODE_MODELS_DEV_DIR", seed.string().c_str());

    acecode::AppConfig cfg;  // no user_override
    acecode::initialize_registry(cfg, "");

    auto reg = acecode::current_registry();
    ASSERT_TRUE(reg);
    EXPECT_TRUE(reg->contains("anthropic"));

    const auto& src = acecode::current_registry_source();
    EXPECT_EQ(src.kind, acecode::RegistrySource::Kind::Bundled);
    ASSERT_TRUE(src.manifest.has_value());
    EXPECT_EQ((*src.manifest)["upstream_commit"], "abc");

    set_env("ACECODE_MODELS_DEV_DIR", nullptr);
}

// 场景：损坏 JSON 不抛异常，降级到 empty 注册表，但仍能查询（返回空）。
TEST(ModelsDevRegistry, CorruptJsonGracefullyEmpty) {
    auto seed = tmp_dir("corrupt");
    write_file(seed / "api.json", "not-json{");
    set_env("ACECODE_MODELS_DEV_DIR", seed.string().c_str());

    acecode::AppConfig cfg;
    EXPECT_NO_THROW(acecode::initialize_registry(cfg, ""));

    auto reg = acecode::current_registry();
    ASSERT_TRUE(reg);
    EXPECT_TRUE(reg->empty());
    EXPECT_EQ(acecode::current_registry_source().kind,
              acecode::RegistrySource::Kind::Empty);

    set_env("ACECODE_MODELS_DEV_DIR", nullptr);
}

// 显式刷新候选必须原子安装；无效候选保留最后有效注册表与随包来源元数据。
TEST(ModelsDevRegistry, RefreshCandidateIsFailureSafeAndPreservesBundledSource) {
    auto seed = tmp_dir("refresh_candidate");
    write_file(seed / "api.json", kMinimalRegistry);
    write_file(seed / "MANIFEST.json", R"({"generated_at":"2026-08-10T00:00:00Z"})");
    set_env("ACECODE_MODELS_DEV_DIR", seed.string().c_str());
    acecode::AppConfig cfg;
    acecode::initialize_registry(cfg, "");
    const auto before = acecode::current_registry();
    ASSERT_TRUE(before->contains("anthropic"));

    EXPECT_FALSE(acecode::install_registry_refresh_candidate(
        nlohmann::json::object(), "https://invalid.test/api.json"));
    EXPECT_EQ(acecode::current_registry().get(), before.get());
    EXPECT_EQ(acecode::current_registry_source().kind,
              acecode::RegistrySource::Kind::Bundled);

    nlohmann::json low_providers = nlohmann::json::object();
    low_providers["only"] = {{"models", nlohmann::json::object()}};
    for (int model = 0; model < 1000; ++model) {
        low_providers["only"]["models"]["model-" + std::to_string(model)] =
            nlohmann::json::object();
    }
    EXPECT_FALSE(acecode::install_registry_refresh_candidate(
        std::move(low_providers), "https://models.dev/api.json"));
    EXPECT_EQ(acecode::current_registry().get(), before.get());
    EXPECT_EQ(acecode::current_registry_source().kind,
              acecode::RegistrySource::Kind::Bundled);

    nlohmann::json garbage_padded_providers = nlohmann::json::object();
    for (int provider = 0; provider < 49; ++provider) {
        auto& models =
            garbage_padded_providers["provider-" + std::to_string(provider)]["models"];
        models = nlohmann::json::object();
        for (int model = 0; model < 21; ++model) {
            models["model-" + std::to_string(model)] = nlohmann::json::object();
        }
    }
    garbage_padded_providers["scalar-padding"] = 1;
    garbage_padded_providers["array-padding"] = nlohmann::json::array({1, 2, 3});
    EXPECT_FALSE(acecode::install_registry_refresh_candidate(
        std::move(garbage_padded_providers), "https://models.dev/api.json"));
    EXPECT_EQ(acecode::current_registry().get(), before.get());
    EXPECT_EQ(acecode::current_registry_source().kind,
              acecode::RegistrySource::Kind::Bundled);

    nlohmann::json low_models = nlohmann::json::object();
    for (int provider = 0; provider < 50; ++provider) {
        auto& models = low_models["provider-" + std::to_string(provider)]["models"];
        models = nlohmann::json::object();
        for (int model = 0; model < 19; ++model) {
            models["model-" + std::to_string(model)] = nlohmann::json::object();
        }
    }
    EXPECT_FALSE(acecode::install_registry_refresh_candidate(
        std::move(low_models), "https://models.dev/api.json"));
    EXPECT_EQ(acecode::current_registry().get(), before.get());

    nlohmann::json valid = nlohmann::json::object();
    for (int provider = 0; provider < 50; ++provider) {
        auto& models = valid["provider-" + std::to_string(provider)]["models"];
        models = nlohmann::json::object();
        for (int model = 0; model < 20; ++model) {
            models["model-" + std::to_string(model)] = nlohmann::json::object();
        }
    }
    EXPECT_TRUE(acecode::install_registry_refresh_candidate(
        std::move(valid), "https://models.dev/api.json"));
    const auto after = acecode::current_registry();
    EXPECT_NE(after.get(), before.get());
    EXPECT_TRUE(after->contains("provider-0"));
    const auto source = acecode::current_registry_source();
    EXPECT_EQ(source.kind, acecode::RegistrySource::Kind::Network);
    ASSERT_TRUE(source.seed_dir.has_value());
    EXPECT_EQ(std::filesystem::path(*source.seed_dir).lexically_normal(),
              seed.lexically_normal());

    set_env("ACECODE_MODELS_DEV_DIR", nullptr);
}
