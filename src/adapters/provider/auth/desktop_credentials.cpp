#include "desktop_credentials.hpp"
#include "platform/process/unique_resources.hpp"
#include "utils/atomic_file.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <type_traits>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#include <wincred.h>
#else
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#include <Security/Security.h>
#elif defined(ACE_HAS_SECRET_SERVICE)
#include <libsecret/secret.h>
#endif
#endif

namespace acecode {
namespace {
namespace fs = std::filesystem;

enum class Item { Refresh, Access };
const char* name_of(Item item) { return item == Item::Refresh ? "refresh" : "access"; }

// --- The credential store of the system. ---

#ifdef _WIN32
std::wstring target_of(Item item) {
    return item == Item::Refresh ? L"ACECode/Desktop/refresh" : L"ACECode/Desktop/access";
}
#elif defined(__APPLE__)
constexpr char service[] = "cc.acecode.desktop";
OSStatus find_item(Item item, UInt32* size, void** data, SecKeychainItemRef* ref) {
    const std::string account = name_of(item);
    return SecKeychainFindGenericPassword(nullptr, sizeof(service) - 1, service,
        static_cast<UInt32>(account.size()), account.c_str(), size, data, ref);
}
#elif defined(ACE_HAS_SECRET_SERVICE)
const SecretSchema schema = {"cc.acecode.desktop", SECRET_SCHEMA_NONE,
                             {{"account", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}};
// A locked keyring asks in a window. Without a screen nobody answers, and the
// call would never return.
bool has_screen() { return std::getenv("DISPLAY") || std::getenv("WAYLAND_DISPLAY"); }
#endif

std::optional<std::string> read_system(Item item) {
#ifdef _WIN32
    PCREDENTIALW raw = nullptr;
    if (::CredReadW(target_of(item).c_str(), CRED_TYPE_GENERIC, 0, &raw)) {
        std::unique_ptr<CREDENTIALW, decltype(&::CredFree)> value(raw, &::CredFree);
        if (raw->CredentialBlobSize)
            return std::string(reinterpret_cast<const char*>(raw->CredentialBlob), raw->CredentialBlobSize);
    } else if (::GetLastError() != ERROR_NOT_FOUND) {
        return std::nullopt;
    }
#elif defined(__APPLE__)
    UInt32 size = 0;
    void* data = nullptr;
    const auto status = find_item(item, &size, &data, nullptr);
    if (status == errSecSuccess) {
        const auto release = [](void* p) { SecKeychainItemFreeContent(nullptr, p); };
        std::unique_ptr<void, decltype(release)> holder(data, release);
        return std::string(static_cast<const char*>(data), size);
    }
    if (status != errSecItemNotFound) return std::nullopt;
#elif defined(ACE_HAS_SECRET_SERVICE)
    if (!has_screen()) return std::nullopt;
    GError* error = nullptr;
    std::unique_ptr<char, decltype(&secret_password_free)> value(
        secret_password_lookup_sync(&schema, nullptr, &error, "account", name_of(item), nullptr),
        &secret_password_free);
    if (error) {
        g_error_free(error);
        return std::nullopt;
    }
    if (value) return std::string(value.get());
#else
    (void)item;
#endif
    return std::string{};
}

bool write_system(Item item, const std::string& token) {
#ifdef _WIN32
    auto target = target_of(item);
    if (token.empty())
        return ::CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) || ::GetLastError() == ERROR_NOT_FOUND;
    CREDENTIALW value{};
    value.Type = CRED_TYPE_GENERIC;
    value.Persist = CRED_PERSIST_LOCAL_MACHINE;
    value.TargetName = target.data();
    value.CredentialBlobSize = static_cast<DWORD>(token.size());
    value.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(token.data()));
    return ::CredWriteW(&value, 0) != FALSE;
#elif defined(__APPLE__)
    SecKeychainItemRef raw = nullptr;
    const auto status = find_item(item, nullptr, nullptr, &raw);
    if (status == errSecItemNotFound) {
        const std::string account = name_of(item);
        return token.empty() || SecKeychainAddGenericPassword(nullptr, sizeof(service) - 1, service,
            static_cast<UInt32>(account.size()), account.c_str(),
            static_cast<UInt32>(token.size()), token.data(), nullptr) == errSecSuccess;
    }
    if (status != errSecSuccess) return false;
    std::unique_ptr<std::remove_pointer_t<SecKeychainItemRef>, decltype(&CFRelease)> held(raw, &CFRelease);
    return (token.empty() ? SecKeychainItemDelete(raw) :
        SecKeychainItemModifyAttributesAndData(raw, nullptr, static_cast<UInt32>(token.size()), token.data())) == errSecSuccess;
#elif defined(ACE_HAS_SECRET_SERVICE)
    if (!has_screen()) return false;
    if (token.empty()) {
        // False as well when there was nothing to remove.
        GError* error = nullptr;
        secret_password_clear_sync(&schema, nullptr, &error, "account", name_of(item), nullptr);
        if (!error) return true;
        g_error_free(error);
        return false;
    }
    return secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, "ACECode Desktop",
                                      token.c_str(), nullptr, nullptr, "account", name_of(item), nullptr);
#else
    (void)item;
    return token.empty();
#endif
}

// --- The file. ---

fs::path file_path() { return path_from_utf8(get_acecode_dir()) / "account-login.json"; }

// The store belongs to the user, whatever the data directory. A process that was
// given another home must neither read nor replace the login in it.
bool has_own_home() {
    if (get_run_mode() != RunMode::User) return false;
    fs::path home;
#ifdef _WIN32
    PWSTR raw = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &raw)) && raw) home = raw;
    ::CoTaskMemFree(raw);
#else
    passwd entry{};
    passwd* found = nullptr;
    std::vector<char> buffer(16384);
    if (::getpwuid_r(::getuid(), &entry, buffer.data(), buffer.size(), &found) == 0 && found && found->pw_dir)
        home = path_from_utf8(found->pw_dir);
#endif
    if (home.empty()) return true;
    std::error_code ec;
    return fs::equivalent(path_from_utf8(resolve_default_data_dir(RunMode::User)).parent_path(), home, ec) && !ec;
}

bool kept_in_file() {
    std::error_code ec;
    return fs::exists(file_path(), ec) || !has_own_home();
}

std::optional<nlohmann::json> read_file() {
    std::error_code ec;
    if (!fs::exists(file_path(), ec)) return ec ? std::nullopt : std::make_optional(nlohmann::json::object());
    std::ifstream in(file_path(), std::ios::binary);
    auto data = nlohmann::json::parse(std::string(std::istreambuf_iterator<char>(in), {}), nullptr, false);
    if (!in) return std::nullopt;
    return data.is_object() ? data : nlohmann::json::object();
}

std::optional<std::string> read_file(Item item) {
    const auto data = read_file();
    if (!data) return std::nullopt;
    const auto found = data->find(name_of(item));
    return found != data->end() && found->is_string() ? found->get<std::string>() : std::string{};
}

bool write_file(Item item, const std::string& value) {
    auto data = read_file().value_or(nlohmann::json::object());
    data[name_of(item)] = value;
    return atomic_write_file(path_to_utf8(file_path()), data.dump(), true);
}
} // namespace

std::optional<std::string> load_desktop_refresh() {
    if (kept_in_file()) return read_file(Item::Refresh);
    static std::atomic<bool> answered{false};
    auto value = read_system(Item::Refresh);
    if (value) answered = true;
    // A store that never answered is not there.
    else if (!answered) value.emplace();
    return value;
}

bool save_desktop_refresh(const std::string& token) {
    const bool file = kept_in_file();
    if (!token.empty()) return (!file && write_system(Item::Refresh, token)) || write_file(Item::Refresh, token);
    bool removed = true;
    if (has_own_home()) {
        write_system(Item::Access, {});
        removed = write_system(Item::Refresh, {}) || file;
    }
    std::error_code ec;
    if (file) fs::remove(file_path(), ec);
    return removed && !ec;
}

std::string load_desktop_access() {
    return (kept_in_file() ? read_file(Item::Access) : read_system(Item::Access)).value_or(std::string{});
}

void save_desktop_access(const std::string& value) {
    // Never the reason for a file: the login would be looked for in it.
    if (kept_in_file()) write_file(Item::Access, value);
    else write_system(Item::Access, value);
}

std::shared_ptr<void> lock_desktop_refresh() {
    // Longer than one token request can take, so a waiter normally sees the
    // holder finish; a stuck holder must not block model requests forever.
    constexpr int wait_ms = 20000;
#ifdef _WIN32
    const HANDLE mutex = ::CreateMutexW(nullptr, FALSE, L"Local\\ACECode-Desktop-Refresh");
    if (!mutex) return nullptr;
    // An abandoned mutex means its holder died mid-exchange; ownership is ours.
    const DWORD wait = ::WaitForSingleObject(mutex, wait_ms);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        ::CloseHandle(mutex);
        return nullptr;
    }
    return std::shared_ptr<void>(mutex, [](void* handle) {
        ::ReleaseMutex(handle);
        ::CloseHandle(handle);
    });
#else
    const std::string path = get_acecode_dir() + "/desktop-account.lock";
    // Closing the file gives the lock back.
    const auto file = std::make_shared<platform::UniqueFd>(::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600));
    if (!*file) return nullptr;
    for (int waited = 0; waited < wait_ms; waited += 100) {
        if (::flock(file->get(), LOCK_EX | LOCK_NB) == 0) return file;
        if (errno != EWOULDBLOCK && errno != EINTR) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return nullptr;
#endif
}
} // namespace acecode
