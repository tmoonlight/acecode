// 插件自带图标的查找与读取。

#include "plugins/plugin_catalog.hpp"
#include "plugin_install/plugin_icon_image.hpp"
#include "plugins/plugin_report.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <chrono>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;

namespace {

const std::string kPng("\x89PNG\r\n\x1a\nrest", 12);
const std::string kWebp("RIFF\x04\0\0\0WEBPrest", 16);

std::optional<PluginIconFile> icon_of(const std::filesystem::path& root) {
    const auto loaded = load_plugin_manifest(root);
    EXPECT_TRUE(loaded.manifest.has_value());
    return loaded.manifest ? find_plugin_icon(root, *loaded.manifest) : std::nullopt;
}

} // namespace

// 场景:ACECode 插件把 icon.png 放在根目录(ACEDive 就是这样打包的),说明文件里什么都不用写。
// 期望:找得到,按内容认出是 PNG;报告里的 icon 版本不为空,换了图版本会变。
TEST(PluginIcon, RootIconNeedsNoManifestField) {
    PluginTempDir dir("icon-root");
    dir.write("p/.acecode-plugin/plugin.json", R"({"name":"p"})");
    dir.write("p/icon.png", kPng);
    const auto icon = icon_of(dir.root() / "p");
    ASSERT_TRUE(icon.has_value());
    const auto image = read_plugin_icon(*icon);
    ASSERT_TRUE(image.has_value());
    EXPECT_EQ(image->bytes, kPng);
    EXPECT_EQ(image->mime, "image/png");

    const auto plugin = load_plugin_at(dir.data_dir(), dir.root() / "p", nullptr, nullptr);
    ASSERT_TRUE(plugin.has_value());
    EXPECT_EQ(build_plugin_report(*plugin)["icon"], icon->version);

    dir.write("p/icon.png", kPng + "more");
    const auto changed = icon_of(dir.root() / "p");
    ASSERT_TRUE(changed.has_value());
    EXPECT_NE(changed->version, icon->version);
}

TEST(PluginIcon, VersionTracksSubsecondChangesAtTheSameSize) {
    PluginTempDir dir("icon-timestamp");
    dir.write("p/.acecode-plugin/plugin.json", R"({"name":"p"})");
    dir.write("p/icon.png", kPng);
    const auto root = dir.root() / "p";
    const auto path = root / "icon.png";
    const auto second = std::chrono::time_point_cast<std::chrono::seconds>(
        std::filesystem::last_write_time(path));
    std::filesystem::last_write_time(path, second + std::chrono::milliseconds(100));
    const auto first = icon_of(root);
    ASSERT_TRUE(first.has_value());
    const auto unchanged = icon_of(root);
    ASSERT_TRUE(unchanged.has_value());
    EXPECT_EQ(first->version, unchanged->version);

    std::filesystem::last_write_time(path, second + std::chrono::milliseconds(200));
    const auto changed = icon_of(root);
    ASSERT_TRUE(changed.has_value());
    EXPECT_NE(first->version, changed->version);
}

// 场景:Codex 插件在 interface 里写了 logo 和 composerIcon。
// 期望:用 logo;logo 是 SVG 或文件不在时依次往后试,最后落到根目录的 icon.png。
TEST(PluginIcon, CodexLogoComesFirstAndFallsBack) {
    PluginTempDir dir("icon-codex");
    dir.write("a/.codex-plugin/plugin.json",
              R"({"name":"a","interface":{"logo":"./assets/logo.webp","composerIcon":"./assets/small.png"}})");
    dir.write("a/assets/logo.webp", kWebp);
    dir.write("a/assets/small.png", kPng);
    dir.write("a/icon.png", kPng);
    const auto logo = icon_of(dir.root() / "a");
    ASSERT_TRUE(logo.has_value());
    EXPECT_EQ(logo->path.filename(), "logo.webp");
    EXPECT_EQ(read_plugin_icon(*logo)->mime, "image/webp");

    dir.write("b/.codex-plugin/plugin.json",
              R"({"name":"b","interface":{"logo":"./logo.svg","composerIcon":"./missing.png"}})");
    dir.write("b/logo.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"/>");
    dir.write("b/icon.png", kPng);
    const auto fallback = icon_of(dir.root() / "b");
    ASSERT_TRUE(fallback.has_value());
    EXPECT_EQ(fallback->path.filename(), "icon.png");
}

// 场景:说明文件把图标指到插件目录外面(想读用户的别的文件),或者把网页改名成 icon.png。
// 期望:目录外的一律不认;内容不是位图的读不出来,不会当图片交给页面。
TEST(PluginIcon, RejectsPathsOutsideAndNonImages) {
    PluginTempDir dir("icon-reject");
    dir.write("secret.png", kPng);
    dir.write("p/.codex-plugin/plugin.json", R"({"name":"p","interface":{"logo":"../secret.png"}})");
    EXPECT_FALSE(icon_of(dir.root() / "p").has_value());

    dir.write("p/icon.png", "<html><script>alert(1)</script></html>");
    const auto fake = icon_of(dir.root() / "p");
    ASSERT_TRUE(fake.has_value());
    EXPECT_FALSE(read_plugin_icon(*fake).has_value());
}

// 场景:图标是空文件,或者超过 1 MB。
// 期望:当作没有图标,报告里的 icon 是空串,页面画插头、不发请求。
TEST(PluginIcon, IgnoresEmptyAndOversizedFiles) {
    PluginTempDir dir("icon-size");
    dir.write("p/.acecode-plugin/plugin.json", R"({"name":"p"})");
    dir.write("p/icon.png", "");
    EXPECT_FALSE(icon_of(dir.root() / "p").has_value());
    dir.write("p/icon.png", kPng + std::string(1024 * 1024, 'x'));
    EXPECT_FALSE(icon_of(dir.root() / "p").has_value());
    const auto plugin = load_plugin_at(dir.data_dir(), dir.root() / "p", nullptr, nullptr);
    ASSERT_TRUE(plugin.has_value());
    EXPECT_EQ(build_plugin_report(*plugin)["icon"], "");
}

// 场景:页面按名字取已安装插件的图标,其中一个插件被停用。
// 期望:停用的也取得到(列表里照样显示它);没装过的名字取不到。
TEST(PluginIcon, ReadsInstalledPluginByName) {
    PluginTempDir dir("icon-installed");
    dir.write("p/.acecode-plugin/plugin.json", R"({"name":"p"})");
    dir.write("p/icon.png", kPng);
    InstalledPlugin record;
    record.name = "p";
    record.enabled = false;
    record.install_path = acecode::path_to_utf8(dir.root() / "p");
    ASSERT_TRUE(put_installed_plugin(dir.data_dir(), record));
    const auto image = read_installed_plugin_icon(dir.data_dir(), "p");
    ASSERT_TRUE(image.has_value());
    EXPECT_EQ(image->bytes, kPng);
    EXPECT_FALSE(read_installed_plugin_icon(dir.data_dir(), "missing").has_value());
}
