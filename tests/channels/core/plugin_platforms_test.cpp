#include <gtest/gtest.h>

#include "channels/core/access.hpp"
#include "channels/core/plugin_platforms.hpp"
#include "channels/core/platforms.hpp"
#include "test_support/channels/core_fakes.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>

// 外部平台插件清单(openspec add-channel-platform-plugins D1 / D2 / D4):解析、扫描、注册,
// 以及插件平台在 Address 校验和本人账号访问规则里的表现。

namespace acecode::channels::core {
namespace {

class PluginManifest : public ::testing::Test {
protected:
    void SetUp() override {
        root = channels::test::temporary("plugin-manifest");
        std::filesystem::create_directories(root / "example");
        std::ofstream(root / "example" / "plugin.exe", std::ios::binary) << "stub";
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    void write(const std::string& dir, const nlohmann::json& manifest) {
        std::filesystem::create_directories(root / dir);
        std::ofstream(root / dir / kPluginManifestFile, std::ios::binary) << manifest.dump();
    }
    nlohmann::json valid() const {
        return {{"schema", kPluginManifestSchema},
                {"name", "example"},
                {"label", "Example IM"},
                {"command", "plugin.exe"},
                {"args", {"--channel-transport", "--cwd", "${manifest_dir}"}},
                {"account", "self"},
                {"features", {"watched_groups", "future-feature"}}};
    }
    std::filesystem::path root;
};

// 场景:连接器目录里一份完整的清单,command 是相对路径,args 里有 ${manifest_dir}。
// 期望:注册为插件平台:命令解析成清单目录下的绝对路径,占位符替换成清单目录,
// 账号模型为本人,声明的 watched_groups 生效、未知能力忽略。
TEST_F(PluginManifest, ParsesRelativeCommandAndManifestDirPlaceholder) {
    write("example", valid());
    const auto result = scan_plugin_platforms(root);
    ASSERT_TRUE(result.errors.empty()) << result.errors.front();
    ASSERT_EQ(result.platforms.size(), 1u);
    const auto& spec = result.platforms[0];
    EXPECT_EQ(spec.name, "example");
    EXPECT_EQ(spec.owner_binding, OwnerBinding::Self);
    EXPECT_TRUE(spec.watched_groups);
    ASSERT_TRUE(spec.plugin);
    EXPECT_EQ(path_from_utf8(spec.plugin->command), std::filesystem::absolute(root / "example" / "plugin.exe").lexically_normal());
    ASSERT_EQ(spec.plugin->args.size(), 3u);
    EXPECT_EQ(spec.plugin->args[2], spec.plugin->manifest_dir);
    EXPECT_TRUE(spec.fields.empty());
}

// 场景:清单写了卡片说明,并把 label / description 交给插件选项 displayName / cardDescription;
// 用户在插件详情里只填了 displayName,cardDescription 留空;另一次填了超过 64 字节的名字。
// 期望:说明取清单里的;名字换成选项的值;选项为空或超长时保留清单默认值。平台名不变。
TEST_F(PluginManifest, DisplayOptionsOverrideLabelAndDescription) {
    auto manifest = valid();
    manifest["description"] = "  在示例 IM 里给自己发消息。 ";
    manifest["labelOption"] = "displayName";
    manifest["descriptionOption"] = "cardDescription";
    auto spec = parse_plugin_manifest(manifest, root / "example", nullptr);
    ASSERT_TRUE(spec);
    EXPECT_EQ(spec->description, "在示例 IM 里给自己发消息。");
    apply_plugin_display_options(*spec, {{"displayName", "内部消息"}, {"cardDescription", "  "}});
    EXPECT_EQ(spec->label, "内部消息");
    EXPECT_EQ(spec->description, "在示例 IM 里给自己发消息。");
    EXPECT_EQ(spec->name, "example");

    auto other = parse_plugin_manifest(manifest, root / "example", nullptr);
    apply_plugin_display_options(*other, {{"displayName", std::string(65, 'x')}, {"cardDescription", "新的说明"}});
    EXPECT_EQ(other->label, "Example IM");
    EXPECT_EQ(other->description, "新的说明");

    // 没有指向选项的清单:选项里同名的值也不生效。
    auto plain = parse_plugin_manifest(valid(), root / "example", nullptr);
    apply_plugin_display_options(*plain, {{"displayName", "内部消息"}});
    EXPECT_EQ(plain->label, "Example IM");
    EXPECT_TRUE(plain->description.empty());
}

// 场景:description 不是字符串或超过 300 字节、labelOption 不是字符串。
// 期望:整份清单跳过并说明原因。
TEST_F(PluginManifest, InvalidDisplayFieldsAreRejected) {
    auto long_description = valid();
    long_description["description"] = std::string(301, 'x');
    std::string error;
    EXPECT_FALSE(parse_plugin_manifest(long_description, root / "example", &error));
    EXPECT_NE(error.find("description"), std::string::npos);
    auto bad_option = valid();
    bad_option["labelOption"] = 3;
    EXPECT_FALSE(parse_plugin_manifest(bad_option, root / "example", &error));
    EXPECT_NE(error.find("labelOption"), std::string::npos);
}

// 场景:名字与内置平台重名、schema 不对、程序不存在、账号模型未知、名字带大写。
// 期望:每份都整份跳过并给出原因;不影响同一目录里其它合法清单。
TEST_F(PluginManifest, InvalidManifestsAreSkippedWithReasons) {
    auto builtin = valid();
    builtin["name"] = "telegram";
    write("a-builtin", builtin);
    auto schema = valid();
    schema["schema"] = "acecode.channel-plugin.v1";
    write("b-schema", schema);
    auto missing = valid();
    missing["command"] = "missing.exe";
    write("c-missing", missing);
    auto account = valid();
    account["account"] = "bot";
    write("d-account", account);
    auto upper = valid();
    upper["name"] = "Example";
    write("e-upper", upper);
    write("example", valid());
    const auto result = scan_plugin_platforms(root);
    EXPECT_EQ(result.errors.size(), 5u);
    ASSERT_EQ(result.platforms.size(), 1u);
    EXPECT_EQ(result.platforms[0].name, "example");
}

// 场景:两个目录声明了同名插件。
// 期望:按目录名排序保留第一个,第二个记一条重名原因。
TEST_F(PluginManifest, DuplicateNamesKeepTheFirstDirectory) {
    std::filesystem::create_directories(root / "z-copy");
    std::ofstream(root / "z-copy" / "plugin.exe", std::ios::binary) << "stub";
    write("example", valid());
    write("z-copy", valid());
    const auto result = scan_plugin_platforms(root);
    ASSERT_EQ(result.platforms.size(), 1u);
    ASSERT_EQ(result.errors.size(), 1u);
    EXPECT_NE(result.errors[0].find("重名"), std::string::npos);
}

// 场景:注册插件平台后查平台表,再离开作用域。
// 期望:内置平台在前、插件在后;Address 接受插件平台名;作用域结束后插件消失。
// 回归保护:Address::valid 曾写死七个平台名,插件平台的绑定读盘会被判为损坏。
TEST_F(PluginManifest, RegistrationExtendsThePlatformTableUntilScopeEnds) {
    write("example", valid());
    {
        ScopedPluginPlatforms scoped(scan_plugin_platforms(root).platforms);
        ASSERT_NE(find_platform_spec("example"), nullptr);
        EXPECT_EQ(platform_names().front(), "qq");
        EXPECT_EQ(platform_names().back(), "example");
        EXPECT_TRUE(test::private_address("me", "example", "me").valid());
    }
    EXPECT_EQ(find_platform_spec("example"), nullptr);
    EXPECT_FALSE(test::private_address("me", "Bad_Name", "me").valid());
}

// 场景:一份清单要同时给 Windows 和其它系统用:command 是无扩展名的脚本,commandWindows 是批处理。
// 期望:Windows 上启动 commandWindows,其它系统启动 command;commandWindows 指向的文件不存在时
// 只在 Windows 上判为不合法。
// 回归保护:清单只有一个 command 时,带脚本入口的插件在 Windows 上卡片出现了却永远启动不了。
TEST_F(PluginManifest, CommandWindowsReplacesCommandOnWindowsOnly) {
    std::ofstream(root / "example" / "connector", std::ios::binary) << "#!/usr/bin/env python3\n";
    std::ofstream(root / "example" / "connector.cmd", std::ios::binary) << "@echo off\r\n";
    auto manifest = valid();
    manifest["command"] = "connector";
    manifest["commandWindows"] = "connector.cmd";
    std::string error;
    const auto spec = parse_plugin_manifest(manifest, root / "example", &error);
    ASSERT_TRUE(spec) << error;
#ifdef _WIN32
    const char* expected = "connector.cmd";
#else
    const char* expected = "connector";
#endif
    EXPECT_EQ(path_from_utf8(spec->plugin->command),
              std::filesystem::absolute(root / "example" / expected).lexically_normal());

    manifest["commandWindows"] = "missing.cmd";
#ifdef _WIN32
    EXPECT_FALSE(parse_plugin_manifest(manifest, root / "example", &error));
#else
    EXPECT_TRUE(parse_plugin_manifest(manifest, root / "example", &error));
#endif
}

// 场景:运行期重新注册插件平台(装 / 卸插件、改插件选项之后的对账):第一次原样再注册一遍,
// 第二次同名平台换了环境变量(插件选项变了),第三次把它整个拿掉。
// 期望:内容没变时 find_platform_spec 还是同一个对象(宿主据此不重启连接);内容变了换成新对象;
// 之前交出去的指针在平台被替换、被移除之后仍然可读(调用点握着裸指针,不能悬空)。
// 回归保护:平台表曾是「宿主构造前注册、之后只读」的静态容器,运行期替换会让读者拿到悬空指针。
TEST_F(PluginManifest, ReRegistrationKeepsUnchangedSpecsAndNeverInvalidatesPointers) {
    write("example", valid());
    const auto scanned = scan_plugin_platforms(root).platforms;
    ScopedPluginPlatforms scoped(scanned);
    const auto* first = find_platform_spec("example");
    ASSERT_NE(first, nullptr);

    register_plugin_platforms(scanned);
    EXPECT_EQ(find_platform_spec("example"), first);

    auto changed = scanned;
    changed[0].plugin->env.emplace_back("ACECODE_PLUGIN_OPTION_TOKEN", "v2");
    register_plugin_platforms(changed);
    const auto* second = find_platform_spec("example");
    ASSERT_NE(second, nullptr);
    EXPECT_NE(second, first);
    ASSERT_EQ(second->plugin->env.size(), 1u);
    EXPECT_TRUE(first->plugin->env.empty());  // 旧对象没被改写,也没被销毁

    register_plugin_platforms({});
    EXPECT_EQ(find_platform_spec("example"), nullptr);
    EXPECT_EQ(first->label, "Example IM");
    EXPECT_EQ(second->plugin->env[0].second, "v2");
    for (const auto& spec : platform_specs()) EXPECT_NE(spec.name, "example");
}

// 场景:同一个平台名既在已安装插件里、又在连接器目录里(插件的钩子把自己拷了一份过去),
// 调用方先放插件那份,再并入连接器目录的扫描结果。
// 期望:先到的那份生效,后到的同名条目跳过并留一条重名原因;不同名的照常并入。
TEST_F(PluginManifest, MergeKeepsTheEarlierSourceOnNameCollision) {
    write("example", valid());
    auto other = valid();
    other["name"] = "other";
    std::filesystem::create_directories(root / "other");
    std::ofstream(root / "other" / "plugin.exe", std::ios::binary) << "stub";
    write("other", other);

    std::string error;
    auto from_plugin = load_plugin_manifest_file(root / "example" / kPluginManifestFile, &error);
    ASSERT_TRUE(from_plugin) << error;
    from_plugin->plugin->env.emplace_back("ACECODE_PLUGIN_NAME", "chat");
    PluginScanResult merged;
    merged.platforms.push_back(*from_plugin);
    merge_plugin_platforms(merged, scan_plugin_platforms(root));

    ASSERT_EQ(merged.platforms.size(), 2u);
    EXPECT_EQ(merged.platforms[0].name, "example");
    EXPECT_EQ(merged.platforms[0].plugin->env.size(), 1u);  // 留下的是插件那份
    EXPECT_EQ(merged.platforms[1].name, "other");
    ASSERT_EQ(merged.errors.size(), 1u);
    EXPECT_NE(merged.errors[0].find("重名"), std::string::npos);

    EXPECT_FALSE(load_plugin_manifest_file(root / "missing" / kPluginManifestFile, &error));
    EXPECT_FALSE(error.empty());
}

// 场景:本人账号模型的平台收到私聊:自己发给自己 / 别人发来;以及群消息。
// 期望:只有自己发给自己的放行并视为机主;其余一律忽略,不产生配对请求。
TEST_F(PluginManifest, SelfAccountAccessOnlyAllowsTheLoggedInAccount) {
    write("example", valid());
    ScopedPluginPlatforms scoped(scan_plugin_platforms(root).platforms);
    AccessControl access;
    PlatformConfig config;
    const auto own = access.evaluate(config, test::message(test::private_address("me", "example", "me"), "hi", "1"),
                                     AccessControl::Clock::now());
    EXPECT_EQ(own.decision, AccessDecision::Allow);
    EXPECT_TRUE(own.owner);
    const auto other = access.evaluate(
        config, test::message(test::private_address("u2", "example", "me"), "hi", "2"), AccessControl::Clock::now());
    EXPECT_EQ(other.decision, AccessDecision::Ignore);
    EXPECT_FALSE(other.created);
    EXPECT_TRUE(access.pending(AccessControl::Clock::now()).empty());
}

// 场景:清单 liveOptions 列出 agentName(登录后由连接程序回填的账号名);对账时只有它的值变了,
// 另一次变的是不在列表里的选项;还有一份 liveOptions 写成了字符串。
// 期望:只有 live 值变时平台表沿用原对象(宿主据此不重启连接程序),原对象里的 live 值换成新的、
// revision 前进;不在列表里的选项变了照旧换新对象(重启);写错的 liveOptions 整份清单跳过。
// 回归:以前任何选项变化都重启连接程序,插件登录后回填账号名会让连接断开重连。
TEST_F(PluginManifest, LiveOptionsChangeWithoutReplacingTheSpec) {
    auto manifest = valid();
    manifest["liveOptions"] = {"agentName"};
    auto parsed = parse_plugin_manifest(manifest, root / "example", nullptr);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->live_options, (std::vector<std::string>{"agentName"}));
    const auto with_live = [&parsed](const std::string& value) {
        auto spec = *parsed;
        spec.plugin->live = std::make_shared<PluginLiveOptions>();
        spec.plugin->live->assign({{"ACECODE_PLUGIN_OPTION_AGENTNAME", value}}, {{"agentName", value}});
        return spec;
    };
    ScopedPluginPlatforms scoped({with_live("a")});
    const auto* first = find_platform_spec("example");
    ASSERT_NE(first, nullptr);
    const auto revision = first->plugin->live->revision();

    register_plugin_platforms({with_live("b")});
    EXPECT_EQ(find_platform_spec("example"), first);
    EXPECT_EQ(first->plugin->live->options()["agentName"], "b");
    EXPECT_GT(first->plugin->live->revision(), revision);

    auto restarted = with_live("b");
    restarted.plugin->env.emplace_back("ACECODE_PLUGIN_OPTION_TOKEN", "v2");
    register_plugin_platforms({restarted});
    EXPECT_NE(find_platform_spec("example"), first);

    std::string error;
    auto bad = valid();
    bad["liveOptions"] = "agentName";
    EXPECT_FALSE(parse_plugin_manifest(bad, root / "example", &error));
    EXPECT_NE(error.find("liveOptions"), std::string::npos);
}

} // namespace
} // namespace acecode::channels::core
