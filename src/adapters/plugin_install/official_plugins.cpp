#include "plugin_install/official_plugins.hpp"

#include "network/proxy_resolver.hpp"
#include "plugins/plugin_manifest.hpp"
#include "plugins/plugin_store.hpp"
#include "themes/theme_store.hpp"
#include "utils/logger.hpp"
#include "utils/semver.hpp"
#include "utils/utf8_path.hpp"

#include <cpr/cpr.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>
#include <system_error>
#include <vector>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::size_t kMaxCatalogBytes = 512 * 1024;
constexpr std::uint64_t kMaxPackageBytes = 16ULL * 1024 * 1024; // 与工坊上架上限一致
constexpr std::size_t kMaxCatalogEntries = 500;

bool is_sha256_hex(const std::string& value) {
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return std::isdigit(c) || (c >= 'a' && c <= 'f');
    });
}

std::string clipped(const json& entry, const char* key, std::size_t limit) {
    if (!entry.contains(key) || !entry[key].is_string()) return {};
    std::string text = entry[key].get<std::string>();
    if (text.size() > limit) text.resize(limit);
    return text;
}

bool is_web_url(const std::string& value) {
    return value.rfind("https://", 0) == 0 || value.rfind("http://", 0) == 0;
}

// 工坊返回的一条记录 → 给页面的一条目录项;不合格的整条丢掉。
std::optional<json> catalog_entry(const json& raw) {
    if (!raw.is_object()) return std::nullopt;
    if (!raw.contains("key") || !raw["key"].is_string()) return std::nullopt;
    const auto& key = raw["key"].get_ref<const std::string&>();
    const std::string name = clipped(raw, "name", 64);
    const std::string version = clipped(raw, "version", 32);
    if (!is_sha256_hex(key) || !is_valid_plugin_name(name) || version.empty()) return std::nullopt;
    const std::string homepage = clipped(raw, "homepage", 300);
    const auto icon_path = "/api/plugins/" + key + "/icon";
    const auto icon = raw.find("icon_url");
    std::uint64_t bytes = 0;
    if (raw.contains("bytes") && raw["bytes"].is_number_unsigned()) bytes = raw["bytes"].get<std::uint64_t>();
    if (bytes > kMaxPackageBytes) return std::nullopt;
    json entry = {
        {"key", key},
        {"name", name},
        {"displayName", clipped(raw, "display_name", 80)},
        {"version", version},
        {"description", clipped(raw, "description", 600)},
        {"author", clipped(raw, "author", 80)},
        {"license", clipped(raw, "license", 40)},
        {"homepage", is_web_url(homepage) ? homepage : std::string{}},
        {"hasIcon", icon != raw.end() && (*icon == icon_path || *icon == "/workshop" + icon_path)},
        {"bytes", bytes},
    };
    if (entry["displayName"].get<std::string>().empty()) entry["displayName"] = name;
    if (raw.contains("components") && raw["components"].is_object() && raw["components"].dump().size() <= 4096) {
        entry["components"] = raw["components"];
    }
    return entry;
}

// 拉取并校验目录;不合格的条目丢掉,同名只留第一条(工坊按最新排在前)。
void fetch_catalog_into(const std::string& update_base,
                        const OfficialPluginTransport& transport,
                        std::string& error,
                        std::string& workshop,
                        std::vector<json>& entries) {
    try {
        workshop = themes::theme_workshop_base(update_base);
    } catch (const std::exception& e) {
        error = e.what();
        return;
    }
    if (!workshop.empty() && workshop.back() != '/') workshop += '/';
    const auto response = transport.fetch(workshop + "api/plugins");
    if (!response.error.empty() || response.status_code != 200) {
        error = response.error.empty()
            ? "Plugin catalog request failed: HTTP " + std::to_string(response.status_code)
            : response.error;
        return;
    }
    if (response.body.size() > kMaxCatalogBytes) {
        error = "Plugin catalog is too large";
        return;
    }
    const json parsed = json::parse(response.body, nullptr, false);
    if (!parsed.is_object() || !parsed.contains("plugins") || !parsed["plugins"].is_array()) {
        error = "Invalid plugin catalog response";
        return;
    }
    std::vector<std::string> seen;
    for (const auto& raw : parsed["plugins"]) {
        if (entries.size() >= kMaxCatalogEntries) break;
        auto entry = catalog_entry(raw);
        if (!entry) continue;
        const std::string name = (*entry)["name"].get<std::string>();
        if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
        seen.push_back(name);
        entries.push_back(std::move(*entry));
    }
}

// 「有更新」只在目录版本严格更新、且本机那份本来就来自官方(预装或官方目录)时成立:
// 预装版本比工坊新时不能「更新」成旧版;同名但从 Claude Code 导入或本地装的插件不是同一个来源,
// 不能被官方包覆盖。版本号解析不了的一律不算更新。
bool catalog_update_available(const InstalledPlugin& installed, const std::string& catalog_version) {
    if (installed.source_type != "official" && installed.source_type != "bundled") return false;
    const auto current = upgrade::parse_sem_version(installed.version);
    const auto offered = upgrade::parse_sem_version(catalog_version);
    return current && offered && upgrade::sem_version_less(*current, *offered);
}

void remove_quietly(const fs::path& path) {
    std::error_code ec;
    fs::remove(path, ec);
}

} // namespace

OfficialPluginTransport default_official_plugin_transport() {
    OfficialPluginTransport transport;
    transport.fetch = [](const std::string& url) { return upgrade::fetch_text(url, 8000); };
    transport.download = [](const std::string& url, const fs::path& output) {
        return upgrade::download_to_file(url, output, 120000);
    };
    transport.fetch_icon = [](const std::string& url) {
        std::string bytes;
        const auto proxy = network::proxy_options_for(url);
        const auto response = cpr::Get(
            cpr::Url{url}, cpr::Timeout{8000}, cpr::Redirect{false},
            network::build_ssl_options(proxy), proxy.proxies, proxy.auth,
            cpr::WriteCallback{[&bytes](std::string_view chunk, intptr_t) {
                if (chunk.size() > kMaxPluginIconBytes - bytes.size()) return false;
                bytes.append(chunk);
                return true;
            }});
        if (response.status_code != 200 || response.error.code != cpr::ErrorCode::OK) return std::string{};
        return bytes;
    };
    return transport;
}

OfficialPluginCatalog::OfficialPluginCatalog(OfficialPluginTransport transport)
    : transport_(std::move(transport)) {}

OfficialPluginCatalog::Snapshot OfficialPluginCatalog::fetched(const std::string& update_base, bool refresh) {
    using namespace std::chrono;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!refresh && cache_ && cached_base_ == update_base) {
            const auto ttl = cache_->error.empty() ? minutes(10) : minutes(1);
            if (steady_clock::now() - cached_at_ < ttl) return cache_;
        }
    }
    // 网络请求不持锁;并发的两次刷新各取各的,最后写入的留在缓存里。
    auto fresh = std::make_shared<Fetched>();
    fetch_catalog_into(update_base, transport_, fresh->error, fresh->workshop, fresh->entries);
    std::lock_guard<std::mutex> lock(mu_);
    cache_ = fresh;
    cached_base_ = update_base;
    cached_at_ = steady_clock::now();
    return fresh;
}

OfficialCatalog OfficialPluginCatalog::list(const std::string& data_dir,
                                            const std::string& update_base,
                                            bool refresh) {
    OfficialCatalog catalog;
    const auto source = fetched(update_base, refresh);
    catalog.workshop = source->workshop;
    if (!source->error.empty()) {
        catalog.error = source->error;
        return catalog;
    }
    const auto store = read_plugin_store(data_dir);
    for (auto entry : source->entries) {
        const std::string name = entry["name"].get<std::string>();
        const auto it = std::find_if(store.plugins.begin(), store.plugins.end(),
                                     [&name](const InstalledPlugin& plugin) { return plugin.name == name; });
        const bool installed = it != store.plugins.end();
        entry["installed"] = installed;
        entry["installedVersion"] = installed ? it->version : std::string{};
        entry["updateAvailable"] = installed && catalog_update_available(*it, entry["version"].get<std::string>());
        catalog.plugins.push_back(std::move(entry));
    }
    catalog.ok = true;
    return catalog;
}

std::optional<PluginIconImage> OfficialPluginCatalog::icon(const std::string& data_dir,
                                                         const std::string& update_base,
                                                         const std::string& key) {
    if (!is_sha256_hex(key) || !transport_.fetch_icon) return std::nullopt;
    const auto source = fetched(update_base, false);
    const auto offered = std::any_of(source->entries.begin(), source->entries.end(), [&key](const json& item) {
        return item["key"] == key && item["hasIcon"] == true;
    });
    if (!offered) return std::nullopt;
    if (auto stored = read_catalog_icon(data_dir, key)) return stored;
    auto image = plugin_icon_from_bytes(transport_.fetch_icon(source->workshop + "api/plugins/" + key + "/icon"));
    if (!image) return std::nullopt;
    std::vector<std::string> keys;
    for (const auto& item : source->entries) keys.push_back(item["key"].get<std::string>());
    std::lock_guard<std::mutex> lock(icon_store_mu_);
    store_catalog_icon(data_dir, key, *image, keys);
    return image;
}

InstallOutcome OfficialPluginCatalog::install(const std::string& data_dir,
                                              const std::string& update_base,
                                              const std::string& key,
                                              std::mutex* install_mutex) {
    InstallOutcome failed;
    if (!is_sha256_hex(key)) {
        failed.error = "Unknown plugin";
        return failed;
    }
    auto source = fetched(update_base, false);
    auto entry = std::find_if(source->entries.begin(), source->entries.end(),
                              [&key](const json& item) { return item["key"] == key; });
    if (entry == source->entries.end() && source->error.empty()) {
        // 缓存可能早于工坊上架新版本:按最新目录再找一次。
        source = fetched(update_base, true);
        entry = std::find_if(source->entries.begin(), source->entries.end(),
                             [&key](const json& item) { return item["key"] == key; });
    }
    if (!source->error.empty()) {
        failed.error = source->error;
        return failed;
    }
    if (entry == source->entries.end()) {
        failed.error = "This plugin is no longer in the catalog";
        return failed;
    }
    const std::string name = (*entry)["name"].get<std::string>();
    const std::string version = (*entry)["version"].get<std::string>();

    const fs::path downloads = path_from_utf8(plugins_home_dir(data_dir)) / ".downloads";
    std::error_code ec;
    fs::create_directories(downloads, ec);
    const fs::path archive = downloads / (key + ".zip");
    remove_quietly(archive);
    const auto response = transport_.download(source->workshop + "api/plugins/" + key + "/download", archive);
    if (!response.error.empty() || response.status_code != 200) {
        remove_quietly(archive);
        failed.error = response.error.empty()
            ? "Download failed: HTTP " + std::to_string(response.status_code)
            : response.error;
        return failed;
    }
    const auto size = fs::file_size(archive, ec);
    if (ec || size == 0 || size > kMaxPackageBytes) {
        remove_quietly(archive);
        failed.error = "Downloaded plugin package has an invalid size";
        return failed;
    }

    InstallRequest request;
    request.source_type = "official";
    request.source_ref = name + "@" + version;
    InstallOutcome outcome;
    {
        std::unique_lock<std::mutex> lock;
        if (install_mutex) lock = std::unique_lock<std::mutex>(*install_mutex);
        outcome = install_plugin_from_path(data_dir, archive, request, key);
    }
    remove_quietly(archive);
    if (outcome.ok && outcome.record.name != name) {
        LOG_WARN("[plugins] official package " + key + " installed as " + outcome.record.name);
    }
    return outcome;
}

} // namespace acecode::plugins
