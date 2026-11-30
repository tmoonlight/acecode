// macOS / Linux:代理凭据存在数据目录下的 proxy-credentials.json(权限 0600)。
// Windows 走凭据管理器(proxy_credential_store_win.cpp)。

#if !_WIN32

#include "proxy_auth.hpp"
#include "utils/atomic_file.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

namespace acecode::network {
namespace {

std::mutex& file_mu() {
    static std::mutex m;
    return m;
}

std::string store_path() {
    return path_to_utf8(path_from_utf8(get_acecode_dir()) / "proxy-credentials.json");
}

nlohmann::json read_store_unlocked() {
    std::ifstream in(path_from_utf8(store_path()), std::ios::binary);
    if (!in) return nlohmann::json::object();
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto root = nlohmann::json::parse(text, nullptr, false);
    return root.is_object() ? root : nlohmann::json::object();
}

bool write_store_unlocked(const nlohmann::json& root) {
    return atomic_write_file(store_path(), root.dump(2), /*restrict_permissions=*/true);
}

} // namespace

std::optional<ProxyCredential> platform_load_proxy_credential(const std::string& key) {
    std::lock_guard<std::mutex> lk(file_mu());
    const auto root = read_store_unlocked();
    const auto found = root.find(key);
    if (found == root.end() || !found->is_object()) return std::nullopt;
    ProxyCredential credential;
    credential.username = found->value("username", std::string{});
    credential.password = found->value("password", std::string{});
    if (credential.username.empty()) return std::nullopt;
    return credential;
}

bool platform_save_proxy_credential(const std::string& key, const ProxyCredential& credential,
                                    std::string* error) {
    std::lock_guard<std::mutex> lk(file_mu());
    auto root = read_store_unlocked();
    root[key] = {{"username", credential.username}, {"password", credential.password}};
    if (!write_store_unlocked(root)) {
        if (error) *error = "could not write proxy-credentials.json";
        return false;
    }
    return true;
}

bool platform_erase_proxy_credential(const std::string& key) {
    std::lock_guard<std::mutex> lk(file_mu());
    auto root = read_store_unlocked();
    if (root.erase(key) == 0) return false;
    return write_store_unlocked(root);
}

} // namespace acecode::network

#endif // !_WIN32
