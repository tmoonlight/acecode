// 登录账号的模型与 config.json 里的合成一份列表,以及把账号模型设成默认。
#include "config/account_models.hpp"
#include "config/saved_models.hpp"
#include "provider/model_resolver.hpp"
#include "session/session_storage.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "tui/model_picker.hpp"
#include <gtest/gtest.h>

#include <memory>

namespace acecode {
namespace {
ModelProfile profile(const std::string& name, const std::string& model) {
    ModelProfile entry;
    entry.name = name;
    entry.provider = "openai";
    entry.base_url = "https://models.example/v1";
    entry.api_key = "key";
    entry.model = model;
    return entry;
}
std::shared_ptr<const DesktopCatalog> catalog(std::int64_t account) {
    auto result = std::make_shared<DesktopCatalog>();
    for (const auto* model : {"aurora", "gpt-6-luna"})
        result->profiles.push_back(profile(account_model_name(account, model), model));
    return result;
}

// 场景:一台新电脑,config.json 里没有模型,只登录了账号。
// 期望:终端开起来就用账号的第一个模型;/model 列表里显示成「模型名 (ACECode)」,当前的有标记。
// 回归:终端只认 config.json,登录了也提示没有模型。
TEST(AccountModels, StartWithoutAnyConfiguration) {
    AppConfig config;
    EXPECT_TRUE(resolve_effective_model(config, std::nullopt, std::nullopt).name.empty());
    config.desktop_catalog = catalog(8);
    const auto first = resolve_effective_model(config, std::nullopt, std::nullopt);
    EXPECT_EQ(first.name, "(acecode:8) aurora");
    const auto rows = build_model_picker_options(config, first.name);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].label, "aurora (ACECode)");
    EXPECT_TRUE(rows[0].is_current);
    EXPECT_EQ(with_account_models(config).default_model_name, first.name);
}

// 场景:自己配过模型又登录了账号;把账号模型设成默认或当前文件夹的模型;之后退出登录或换了账号。
// 期望:没设默认时仍用自己的;设了就用账号的;账号不在了退回自己的第一个,不报错。
TEST(AccountModels, JoinTheConfiguredOnes) {
    AppConfig config;
    config.saved_models = {profile("mine", "llama-3")};
    config.default_model_name = "mine";
    config.desktop_catalog = catalog(8);
    EXPECT_EQ(available_models(config).size(), 3u);
    EXPECT_EQ(resolve_effective_model(config, std::nullopt, std::nullopt).name, "mine");
    const auto luna = account_model_name(8, "gpt-6-luna");
    EXPECT_EQ(resolve_effective_model(config, luna, std::nullopt).name, luna);
    config.default_model_name = luna;
    EXPECT_EQ(resolve_effective_model(config, std::nullopt, std::nullopt).name, luna);
    EXPECT_EQ(with_account_models(config).default_model_name, luna);
    for (const auto& other : {std::shared_ptr<const DesktopCatalog>(), catalog(9)}) {
        config.desktop_catalog = other;
        EXPECT_EQ(resolve_effective_model(config, std::nullopt, std::nullopt).name, "mine");
        EXPECT_TRUE(with_account_models(config).default_model_name.empty());
    }
}

// 场景:把账号模型设成默认,存盘后重新加载;config.json 里分别有、没有自己的模型。
// 期望:默认原样保留,账号模型本身不写进文件;不存在的普通名字仍按老规矩修掉。
// 回归:加载时当成「默认模型不存在」,改回第一个并写回文件。
TEST(AccountModels, AnAccountModelStaysTheDefault) {
    acecode_test::MemoryTestHome home("account-default");
    const auto luna = account_model_name(8, "gpt-6-luna");
    for (const bool own : {false, true}) {
        AppConfig config;
        if (own) config.saved_models = {profile("mine", "llama-3")};
        config.default_model_name = luna;
        config.desktop_catalog = catalog(8);
        save_config(config);
        const auto loaded = load_config();
        EXPECT_EQ(loaded.default_model_name, luna);
        EXPECT_EQ(loaded.saved_models.size(), own ? 1u : 0u);
    }
    std::string error;
    EXPECT_TRUE(validate_saved_models({profile("mine", "llama-3")}, luna, error)) << error;
    EXPECT_FALSE(validate_saved_models({profile("mine", "llama-3")}, "gone", error));
}
} // namespace
} // namespace acecode
