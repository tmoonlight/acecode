#include "plugins/plugin_secret_store.hpp"

#include "utils/state_file.hpp"
#include "utils/utf8_path.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <utility>

#ifdef _WIN32
#include "utils/encoding.hpp"
#include <windows.h>
#include <wincred.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#else
#include <sys/stat.h>
#endif

namespace acecode::plugins {
namespace {

// 测试与没有系统凭据库时都要用到的内存实现。
class MemoryBackend final : public PluginSecretBackend {
public:
    std::optional<std::string> read(const std::string& data_dir, const std::string& key) override {
        std::lock_guard<std::mutex> lock(mu_);
        const auto found = values_.find(data_dir + '\n' + key);
        return found == values_.end() ? std::string{} : found->second;
    }
    bool write(const std::string& data_dir, const std::string& key, const std::string& value) override {
        if (value.empty()) return erase(data_dir, key);
        std::lock_guard<std::mutex> lock(mu_);
        values_[data_dir + '\n' + key] = value;
        return true;
    }
    bool erase(const std::string& data_dir, const std::string& key) override {
        std::lock_guard<std::mutex> lock(mu_);
        values_.erase(data_dir + '\n' + key);
        return true;
    }

private:
    std::mutex mu_;
    std::map<std::string, std::string> values_;
};

#ifdef _WIN32
std::wstring credential_target(const std::string& key) {
    return utf8_to_wide("ACECode/plugin-option/" + key);
}

class SystemBackend final : public PluginSecretBackend {
public:
    std::optional<std::string> read(const std::string&, const std::string& key) override {
        const auto target = credential_target(key);
        PCREDENTIALW raw = nullptr;
        if (!::CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &raw)) {
            if (::GetLastError() == ERROR_NOT_FOUND) return std::string{};
            return std::nullopt;
        }
        std::unique_ptr<CREDENTIALW, decltype(&::CredFree)> holder(raw, &::CredFree);
        if (!raw->CredentialBlobSize) return std::string{};
        return std::string(reinterpret_cast<const char*>(raw->CredentialBlob), raw->CredentialBlobSize);
    }
    bool write(const std::string& data_dir, const std::string& key, const std::string& value) override {
        if (value.empty()) return erase(data_dir, key);
        if (value.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) return false;
        auto target = credential_target(key);
        CREDENTIALW credential{};
        credential.Type = CRED_TYPE_GENERIC;
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        credential.TargetName = target.data();
        credential.CredentialBlobSize = static_cast<DWORD>(value.size());
        credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(value.data()));
        return ::CredWriteW(&credential, 0) != FALSE;
    }
    bool erase(const std::string&, const std::string& key) override {
        const auto target = credential_target(key);
        return ::CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) || ::GetLastError() == ERROR_NOT_FOUND;
    }
};
#elif defined(__APPLE__)
constexpr char kService[] = "cc.acecode.plugin-options";

class SystemBackend final : public PluginSecretBackend {
public:
    std::optional<std::string> read(const std::string&, const std::string& key) override {
        UInt32 size = 0;
        void* data = nullptr;
        const auto status = SecKeychainFindGenericPassword(nullptr, sizeof(kService) - 1, kService,
            static_cast<UInt32>(key.size()), key.data(), &size, &data, nullptr);
        if (status == errSecItemNotFound) return std::string{};
        if (status != errSecSuccess) return std::nullopt;
        std::string value(static_cast<const char*>(data), size);
        SecKeychainItemFreeContent(nullptr, data);
        return value;
    }
    bool write(const std::string& data_dir, const std::string& key, const std::string& value) override {
        if (value.empty()) return erase(data_dir, key);
        SecKeychainItemRef item = nullptr;
        const auto status = SecKeychainFindGenericPassword(nullptr, sizeof(kService) - 1, kService,
            static_cast<UInt32>(key.size()), key.data(), nullptr, nullptr, &item);
        if (status == errSecItemNotFound) {
            return SecKeychainAddGenericPassword(nullptr, sizeof(kService) - 1, kService,
                       static_cast<UInt32>(key.size()), key.data(),
                       static_cast<UInt32>(value.size()), value.data(), nullptr) == errSecSuccess;
        }
        if (status != errSecSuccess) return false;
        const bool ok = SecKeychainItemModifyAttributesAndData(
                            item, nullptr, static_cast<UInt32>(value.size()), value.data()) == errSecSuccess;
        CFRelease(item);
        return ok;
    }
    bool erase(const std::string&, const std::string& key) override {
        SecKeychainItemRef item = nullptr;
        const auto status = SecKeychainFindGenericPassword(nullptr, sizeof(kService) - 1, kService,
            static_cast<UInt32>(key.size()), key.data(), nullptr, nullptr, &item);
        if (status == errSecItemNotFound) return true;
        if (status != errSecSuccess) return false;
        const bool ok = SecKeychainItemDelete(item) == errSecSuccess;
        CFRelease(item);
        return ok;
    }
};
#else
// 没有统一的系统凭据库:<数据目录>/plugins/secrets.json,只有本人可读写。
std::string secrets_path(const std::string& data_dir) {
    return path_to_utf8(path_from_utf8(data_dir) / "plugins" / "secrets.json");
}

class SystemBackend final : public PluginSecretBackend {
public:
    std::optional<std::string> read(const std::string& data_dir, const std::string& key) override {
        const auto state = read_state_json_at(secrets_path(data_dir));
        if (!state.is_object() || !state.contains("values") || !state["values"].is_object()) return std::string{};
        const auto& values = state["values"];
        const auto found = values.find(key);
        if (found == values.end() || !found->is_string()) return std::string{};
        return found->get<std::string>();
    }
    bool write(const std::string& data_dir, const std::string& key, const std::string& value) override {
        const auto path = secrets_path(data_dir);
        const auto result = update_state_json_at(path, [&key, &value](nlohmann::json& state) {
            if (!state.is_object()) state = nlohmann::json::object();
            if (!state.contains("values") || !state["values"].is_object()) state["values"] = nlohmann::json::object();
            if (value.empty()) {
                state["values"].erase(key);
            } else {
                state["values"][key] = value;
            }
            state["version"] = 1;
            return true;
        });
        ::chmod(path.c_str(), S_IRUSR | S_IWUSR);
        return static_cast<bool>(result);
    }
    bool erase(const std::string& data_dir, const std::string& key) override {
        return write(data_dir, key, std::string{});
    }
};
#endif

struct BackendSlot {
    std::mutex mu;
    std::shared_ptr<PluginSecretBackend> current = std::make_shared<SystemBackend>();
};

BackendSlot& backend_slot() {
    static BackendSlot slot;
    return slot;
}

} // namespace

std::string plugin_secret_key(const std::string& store_id,
                              const std::string& plugin,
                              const std::string& option) {
    return store_id + "/" + plugin + "/" + option;
}

std::shared_ptr<PluginSecretBackend> plugin_secret_backend() {
    auto& slot = backend_slot();
    std::lock_guard<std::mutex> lock(slot.mu);
    return slot.current;
}

std::shared_ptr<PluginSecretBackend> make_memory_plugin_secret_backend() {
    return std::make_shared<MemoryBackend>();
}

ScopedPluginSecretBackend::ScopedPluginSecretBackend(std::shared_ptr<PluginSecretBackend> backend)
    : backend_(backend ? std::move(backend) : make_memory_plugin_secret_backend()) {
    auto& slot = backend_slot();
    std::lock_guard<std::mutex> lock(slot.mu);
    previous_ = std::exchange(slot.current, backend_);
}

ScopedPluginSecretBackend::~ScopedPluginSecretBackend() {
    auto& slot = backend_slot();
    std::lock_guard<std::mutex> lock(slot.mu);
    slot.current = std::move(previous_);
}

} // namespace acecode::plugins
