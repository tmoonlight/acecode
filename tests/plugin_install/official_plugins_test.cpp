// 官方插件目录(主题工坊 /api/plugins)的单元测试。网络全部用注入的假传输,数据目录在
// 临时目录里,不碰开发者真实的 ~/.acecode,也不访问真实工坊。

#include "plugin_install/bundled_plugins.hpp"
#include "plugin_install/official_plugins.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>
#include <zip.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

// 更新源 http://127.0.0.1:8080/ → 工坊地址是端口加 10000。
constexpr const char* kUpdateBase = "http://127.0.0.1:8080/";
constexpr const char* kWorkshop = "http://127.0.0.1:18080/";

std::string make_plugin_zip(const PluginTempDir& dir, const std::string& name, const std::string& version) {
    const auto path = dir.root() / (name + "-" + version + ".zip");
    int error = 0;
    zip_t* archive = zip_open(acecode::path_to_utf8(path).c_str(), ZIP_CREATE | ZIP_TRUNCATE, &error);
    EXPECT_NE(archive, nullptr);
    const std::map<std::string, std::string> files = {
        {name + "/.acecode-plugin/plugin.json", json{{"name", name}, {"version", version}, {"description", "d"}}.dump()},
        {name + "/commands/hello.md", "---\ndescription: hi\n---\nSay hi.\n"},
    };
    std::vector<std::string> keep;
    keep.reserve(files.size());
    for (const auto& [entry, bytes] : files) {
        keep.push_back(bytes);
        zip_source_t* source = zip_source_buffer(archive, keep.back().data(), keep.back().size(), 0);
        EXPECT_GE(zip_file_add(archive, entry.c_str(), source, ZIP_FL_ENC_UTF_8), 0);
    }
    EXPECT_EQ(zip_close(archive), 0);
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

json record(const std::string& key, const std::string& name, const std::string& version) {
    return {{"key", key}, {"sha256", key}, {"name", name}, {"display_name", name + " display"},
            {"version", version}, {"description", "desc"}, {"author", "ACECode"}, {"license", "MIT"},
            {"homepage", "https://example.invalid/" + name}, {"bytes", 100},
            {"components", {{"commands", 1}}}, {"download_url", "/api/plugins/" + key + "/download"}};
}

// 假工坊:按地址返回目录与插件包,并记下被请求过的地址。
struct FakeWorkshop {
    json catalog = {{"plugins", json::array()}};
    std::map<std::string, std::string> packages; // key -> zip 字节
    std::string icon;
    std::vector<std::string> requested;
    long catalog_status = 200;

    OfficialPluginTransport transport() {
        OfficialPluginTransport t;
        t.fetch = [this](const std::string& url) {
            requested.push_back(url);
            acecode::upgrade::HttpTextResult result;
            result.status_code = catalog_status;
            if (url == std::string(kWorkshop) + "api/plugins") result.body = catalog.dump();
            return result;
        };
        t.fetch_icon = [this](const std::string& url) {
            requested.push_back(url);
            return icon;
        };
        t.download = [this](const std::string& url, const std::filesystem::path& output) {
            requested.push_back(url);
            acecode::upgrade::DownloadResult result;
            for (const auto& [key, bytes] : packages) {
                if (url == std::string(kWorkshop) + "api/plugins/" + key + "/download") {
                    std::ofstream out(output, std::ios::binary);
                    out << bytes;
                    result.status_code = 200;
                    result.bytes_written = bytes.size();
                    return result;
                }
            }
            result.status_code = 404;
            return result;
        };
        return t;
    }
};

// 此刻存在本机的目录图标(文件名就是插件包的 key)。
std::vector<std::string> stored_icons(const PluginTempDir& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& item : std::filesystem::directory_iterator(
             acecode::path_from_utf8(dir.data_dir()) / "plugins" / "catalog-icons", ec)) {
        names.push_back(acecode::path_to_utf8(item.path().filename()));
    }
    std::sort(names.begin(), names.end());
    return names;
}

json record_with_icon(const std::string& key, const std::string& name, const std::string& version) {
    json entry = record(key, name, version);
    entry["icon_url"] = "/workshop/api/plugins/" + key + "/icon";
    return entry;
}

} // namespace

// 场景:工坊目录里有合法条目、key 不是 SHA-256 的坏条目、同名的旧版本,本机已装其中一个的旧版。
// 期望:坏条目丢掉;同名只留第一条(工坊按最新排在前);已安装的标出本机版本和「有更新」;
// 字段改成页面用的驼峰名。
TEST(OfficialPlugins, CatalogDropsBadEntriesAndMergesInstalledState) {
    PluginTempDir dir("official-catalog");
    const std::string fireworks_key(64, 'a');
    const std::string typesafe_key(64, 'b');
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({
        record(fireworks_key, "fireworks", "1.1.0"),
        record(std::string(64, 'c'), "fireworks", "1.0.0"),
        record("not-a-sha", "broken", "1.0.0"),
        record(typesafe_key, "typesafe", "0.5.7"),
    });
    InstalledPlugin installed;
    installed.name = "fireworks";
    installed.version = "1.0.0";
    installed.install_path = acecode::path_to_utf8(dir.root() / "fw");
    installed.source_type = "bundled";
    ASSERT_TRUE(put_installed_plugin(dir.data_dir(), installed));

    OfficialPluginCatalog official(workshop.transport());
    const auto catalog = official.list(dir.data_dir(), kUpdateBase);
    ASSERT_TRUE(catalog.ok) << catalog.error;
    EXPECT_EQ(catalog.workshop, kWorkshop);
    ASSERT_EQ(catalog.plugins.size(), 2u) << catalog.plugins.dump();
    EXPECT_EQ(catalog.plugins[0]["name"], "fireworks");
    EXPECT_EQ(catalog.plugins[0]["displayName"], "fireworks display");
    EXPECT_EQ(catalog.plugins[0]["installed"], true);
    EXPECT_EQ(catalog.plugins[0]["installedVersion"], "1.0.0");
    EXPECT_EQ(catalog.plugins[0]["updateAvailable"], true);
    EXPECT_EQ(catalog.plugins[1]["name"], "typesafe");
    EXPECT_EQ(catalog.plugins[1]["installed"], false);
    EXPECT_FALSE(catalog.plugins[1].contains("download_url"));
}

TEST(OfficialPlugins, OnlyFetchesAdvertisedIconsByCatalogKey) {
    PluginTempDir dir("official-icons");
    const std::string key(64, 'a'), other(64, 'b'), legacy(64, 'c');
    FakeWorkshop workshop;
    auto listed = record(key, "listed", "1.0.0");
    listed["icon_url"] = "/workshop/api/plugins/" + key + "/icon";
    auto foreign = record(other, "other", "1.0.0");
    foreign["icon_url"] = "https://example.invalid/icon.png";
    workshop.catalog["plugins"] = json::array({listed, foreign, record(legacy, "legacy", "1.0.0"),
                                              record(key + "x", "invalid", "1.0.0")});
    OfficialPluginCatalog official(workshop.transport());
    const auto catalog = official.list(dir.data_dir(), kUpdateBase);
    ASSERT_EQ(catalog.plugins.size(), 3u);
    EXPECT_EQ(catalog.plugins[0]["hasIcon"], true);
    EXPECT_FALSE(catalog.plugins[0].contains("icon_url"));
    EXPECT_EQ(catalog.plugins[1]["hasIcon"], false);
    EXPECT_EQ(catalog.plugins[2]["hasIcon"], false);
    EXPECT_FALSE(official.icon(dir.data_dir(), kUpdateBase, "../bad"));
    EXPECT_FALSE(official.icon(dir.data_dir(), kUpdateBase, std::string(64, 'd')));
    EXPECT_FALSE(official.icon(dir.data_dir(), kUpdateBase, other));
    EXPECT_FALSE(official.icon(dir.data_dir(), kUpdateBase, legacy));
    EXPECT_EQ(workshop.requested.size(), 1u);

    // 太大、不是位图或空的都不给页面,也不存盘:工坊修好之后再取就能成功。
    const std::string webp("RIFF\x04\0\0\0WEBP", 12);
    for (const auto& bad : {webp + std::string(kMaxPluginIconBytes, 'x'), std::string("<svg/>"), std::string()}) {
        workshop.icon = bad;
        EXPECT_FALSE(official.icon(dir.data_dir(), kUpdateBase, key));
    }
    EXPECT_TRUE(stored_icons(dir).empty());
    workshop.requested.resize(1);
    workshop.icon = webp;
    const auto image = official.icon(dir.data_dir(), kUpdateBase, key);
    ASSERT_TRUE(image);
    EXPECT_EQ(image->mime, "image/webp");
    EXPECT_EQ(image->bytes, workshop.icon);
    ASSERT_EQ(workshop.requested.size(), 2u);
    EXPECT_EQ(workshop.requested.back(), std::string(kWorkshop) + "api/plugins/" + key + "/icon");
    workshop.catalog["plugins"] = json::array();
    ASSERT_TRUE(official.list(dir.data_dir(), kUpdateBase, true).ok);
    const auto before = workshop.requested.size();
    EXPECT_FALSE(official.icon(dir.data_dir(), kUpdateBase, key));
    EXPECT_EQ(workshop.requested.size(), before);
}

// 场景:一个插件都没装就打开插件页;之后点刷新、重启或换工作区(另一个 daemon,同一个数据目录)再打开。
// 期望:图标只向工坊取一次,之后都读本机存的那份,新起的 daemon 连图标请求都不发。
TEST(OfficialPlugins, CatalogIconIsFetchedOnceAndKeptOnDisk) {
    PluginTempDir dir("official-icon-kept");
    const std::string key(64, 'a');
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({record_with_icon(key, "dive", "1.0.0")});
    workshop.icon = std::string("\x89PNG\r\n\x1a\nfirst", 13);
    const auto icon_requests = [&workshop] {
        return std::count(workshop.requested.begin(), workshop.requested.end(),
                          std::string(kWorkshop) + "api/plugins/" + std::string(64, 'a') + "/icon");
    };
    OfficialPluginCatalog first(workshop.transport());
    ASSERT_TRUE(first.icon(dir.data_dir(), kUpdateBase, key));
    first.list(dir.data_dir(), kUpdateBase, true);
    ASSERT_TRUE(first.icon(dir.data_dir(), kUpdateBase, key));
    OfficialPluginCatalog second(workshop.transport());
    const auto kept = second.icon(dir.data_dir(), kUpdateBase, key);
    ASSERT_TRUE(kept);
    EXPECT_EQ(kept->bytes, workshop.icon);
    EXPECT_EQ(kept->mime, "image/png");
    EXPECT_EQ(icon_requests(), 1);
}

// 场景:目录里两个插件都有图标,其中一个出了新版本(包变了,key 跟着变),图标也换了。
// 期望:只重新取这一个;它旧版本存的图标删掉,没变的插件那份留着、不重取。
TEST(OfficialPlugins, NewVersionReplacesOnlyItsOwnStoredIcon) {
    PluginTempDir dir("official-icon-update");
    const std::string old_key(64, 'a'), new_key(64, 'b'), other(64, 'c');
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({record_with_icon(old_key, "dive", "1.0.0"),
                                              record_with_icon(other, "calc", "1.0.0")});
    workshop.icon = std::string("\x89PNG\r\n\x1a\nold", 11);
    OfficialPluginCatalog official(workshop.transport());
    ASSERT_TRUE(official.icon(dir.data_dir(), kUpdateBase, old_key));
    ASSERT_TRUE(official.icon(dir.data_dir(), kUpdateBase, other));
    EXPECT_EQ(stored_icons(dir), (std::vector<std::string>{old_key, other}));

    workshop.catalog["plugins"] = json::array({record_with_icon(new_key, "dive", "1.1.0"),
                                              record_with_icon(other, "calc", "1.0.0")});
    workshop.icon = std::string("\x89PNG\r\n\x1a\nnew", 11);
    official.list(dir.data_dir(), kUpdateBase, true);
    const auto updated = official.icon(dir.data_dir(), kUpdateBase, new_key);
    const auto unchanged = official.icon(dir.data_dir(), kUpdateBase, other);
    ASSERT_TRUE(updated && unchanged);
    EXPECT_EQ(updated->bytes, workshop.icon);
    EXPECT_NE(unchanged->bytes, workshop.icon);
    EXPECT_EQ(stored_icons(dir), (std::vector<std::string>{new_key, other}));
}

// 场景:工坊没部署或连不上(HTTP 404)。
// 期望:ok=false、目录为空、带原因,调用方据此只显示已安装的插件。
TEST(OfficialPlugins, UnavailableCatalogIsReportedNotThrown) {
    PluginTempDir dir("official-down");
    FakeWorkshop workshop;
    workshop.catalog_status = 404;
    OfficialPluginCatalog official(workshop.transport());
    const auto catalog = official.list(dir.data_dir(), kUpdateBase);
    EXPECT_FALSE(catalog.ok);
    EXPECT_TRUE(catalog.plugins.empty());
    EXPECT_NE(catalog.error.find("404"), std::string::npos) << catalog.error;
}

// 场景:点「安装」一个目录里的插件。
// 期望:从工坊按 key 拼出的地址下载、按 SHA-256 核对后安装;安装来源记为 official;
// 临时下载文件删掉。
TEST(OfficialPlugins, InstallsCatalogEntryByKey) {
    PluginTempDir dir("official-install");
    const std::string bytes = make_plugin_zip(dir, "hello-kit", "1.0.0");
    const std::string key = acecode::sha256_hex(bytes);
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({record(key, "hello-kit", "1.0.0")});
    workshop.packages[key] = bytes;

    OfficialPluginCatalog official(workshop.transport());
    const auto outcome = official.install(dir.data_dir(), kUpdateBase, key);
    ASSERT_TRUE(outcome.ok) << outcome.error;
    EXPECT_EQ(outcome.record.name, "hello-kit");
    EXPECT_EQ(outcome.record.source_type, "official");
    EXPECT_EQ(outcome.record.source_ref, "hello-kit@1.0.0");
    EXPECT_TRUE(outcome.record.enabled);
    EXPECT_EQ(workshop.requested.back(), std::string(kWorkshop) + "api/plugins/" + key + "/download");
    const auto downloads = std::filesystem::path(acecode::path_from_utf8(plugins_home_dir(dir.data_dir()))) / ".downloads";
    EXPECT_FALSE(std::filesystem::exists(downloads / (key + ".zip")));
}

// 场景:客户端传来一个目录里没有的 key(或者根本不是 SHA-256)。
// 期望:直接拒绝,不发起任何下载 —— 这个接口不能被用来让 daemon 下载任意地址。
TEST(OfficialPlugins, RefusesKeysOutsideTheCatalog) {
    PluginTempDir dir("official-unknown");
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({record(std::string(64, 'a'), "fireworks", "1.0.0")});
    OfficialPluginCatalog official(workshop.transport());
    const auto unknown = official.install(dir.data_dir(), kUpdateBase, std::string(64, 'f'));
    EXPECT_FALSE(unknown.ok);
    const auto bogus = official.install(dir.data_dir(), kUpdateBase, "../../etc/passwd");
    EXPECT_FALSE(bogus.ok);
    for (const auto& url : workshop.requested) {
        EXPECT_EQ(url.find("/download"), std::string::npos) << url;
    }
}

// 场景:工坊返回的包与目录里的 SHA-256 对不上(被替换或传输损坏)。
// 期望:安装失败,本机没有安装记录。
TEST(OfficialPlugins, RejectsPackageWhoseHashDoesNotMatch) {
    PluginTempDir dir("official-mismatch");
    const std::string bytes = make_plugin_zip(dir, "hello-kit", "1.0.0");
    const std::string key(64, 'd');
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({record(key, "hello-kit", "1.0.0")});
    workshop.packages[key] = bytes;
    OfficialPluginCatalog official(workshop.transport());
    const auto outcome = official.install(dir.data_dir(), kUpdateBase, key);
    EXPECT_FALSE(outcome.ok);
    EXPECT_FALSE(find_installed_plugin(dir.data_dir(), "hello-kit").has_value());
}

// 场景:目录第一次拿不到(工坊没部署),随后工坊上线。
// 期望:失败结果被缓存,短时间内再打开页面不重复等网络;传 refresh 时重新请求并拿到目录。
TEST(OfficialPlugins, CachesCatalogAndRefreshBypassesCache) {
    PluginTempDir dir("official-cache");
    FakeWorkshop workshop;
    workshop.catalog_status = 404;
    OfficialPluginCatalog official(workshop.transport());
    EXPECT_FALSE(official.list(dir.data_dir(), kUpdateBase).ok);
    workshop.catalog_status = 200;
    workshop.catalog["plugins"] = json::array({record(std::string(64, 'a'), "fireworks", "1.0.0")});
    EXPECT_FALSE(official.list(dir.data_dir(), kUpdateBase).ok);
    EXPECT_EQ(workshop.requested.size(), 1u);
    const auto refreshed = official.list(dir.data_dir(), kUpdateBase, true);
    EXPECT_TRUE(refreshed.ok) << refreshed.error;
    EXPECT_EQ(refreshed.plugins.size(), 1u);
}

// 场景(回归):预装的插件从官方目录更新后,安装来源变成 official;用户随后卸载它。
// 期望:卸载照样记为「不再自动装回」,下次启动的预装同步不会把它装回来。
// bug 表现:只有来源是 bundled 才记,更新过的预装插件卸载后每次启动都会回来。
TEST(OfficialPlugins, UninstallAfterCatalogUpdateStaysUninstalled) {
    PluginTempDir dir("official-dismiss");
    dir.write("bundled/hello-kit/.acecode-plugin/plugin.json",
              json{{"name", "hello-kit"}, {"version", "1.0.0"}, {"description", "d"}}.dump());
    dir.write("bundled/hello-kit/commands/hello.md", "---\ndescription: hi\n---\nSay hi.\n");
    const auto bundled_dir = dir.root() / "bundled";
    ASSERT_EQ(reconcile_bundled_plugins(dir.data_dir(), bundled_dir).installed.size(), 1u);

    const std::string bytes = make_plugin_zip(dir, "hello-kit", "1.1.0");
    const std::string key = acecode::sha256_hex(bytes);
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({record(key, "hello-kit", "1.1.0")});
    workshop.packages[key] = bytes;
    OfficialPluginCatalog official(workshop.transport());
    const auto updated = official.install(dir.data_dir(), kUpdateBase, key);
    ASSERT_TRUE(updated.ok) << updated.error;
    EXPECT_TRUE(updated.updated);
    EXPECT_EQ(updated.record.source_type, "official");

    // 预装同步不会把官方更新过的版本降回去。
    reconcile_bundled_plugins(dir.data_dir(), bundled_dir);
    EXPECT_EQ(find_installed_plugin(dir.data_dir(), "hello-kit")->version, "1.1.0");

    ASSERT_TRUE(uninstall_plugin(dir.data_dir(), "hello-kit", false));
    const auto again = reconcile_bundled_plugins(dir.data_dir(), bundled_dir);
    EXPECT_TRUE(again.installed.empty());
    EXPECT_FALSE(find_installed_plugin(dir.data_dir(), "hello-kit").has_value());
}

// 场景:本机已装的版本与目录不同,但不该提示「更新」的几种情况。
// 期望:只有来源是预装 / 官方、且目录版本严格更新时才标「有更新」:
// 预装版本比工坊新(点更新等于降级)、同名插件是从 Claude Code 导入的(会被官方包覆盖)、
// 版本号解析不了,都不算更新。
TEST(OfficialPlugins, UpdateOnlyForNewerVersionOfOfficialCopy) {
    PluginTempDir dir("official-update");
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({
        record(std::string(64, 'a'), "newer", "1.2.0"),
        record(std::string(64, 'b'), "older", "1.0.0"),
        record(std::string(64, 'c'), "imported", "2.0.0"),
        record(std::string(64, 'd'), "odd", "nightly"),
    });
    const auto put = [&dir](const std::string& name, const std::string& version, const std::string& source) {
        InstalledPlugin p;
        p.name = name;
        p.version = version;
        p.source_type = source;
        p.install_path = acecode::path_to_utf8(dir.root() / name);
        ASSERT_TRUE(put_installed_plugin(dir.data_dir(), p));
    };
    put("newer", "1.1.9", "official");
    put("older", "1.1.0", "bundled");
    put("imported", "1.0.0", "claude");
    put("odd", "1.0.0", "official");
    OfficialPluginCatalog official(workshop.transport());
    const auto catalog = official.list(dir.data_dir(), kUpdateBase);
    ASSERT_TRUE(catalog.ok) << catalog.error;
    std::map<std::string, bool> update;
    for (const auto& entry : catalog.plugins) update[entry["name"]] = entry["updateAvailable"].get<bool>();
    EXPECT_TRUE(update["newer"]);
    EXPECT_FALSE(update["older"]);
    EXPECT_FALSE(update["imported"]);
    EXPECT_FALSE(update["odd"]);
}
