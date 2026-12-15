#include "desktop_credentials.hpp"
#include <memory>
#include <type_traits>

#ifdef _WIN32
#include <windows.h>
#include <wincred.h>
#else
#include "utils/paths.hpp"
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
#ifdef __APPLE__
#include <Security/Security.h>
#elif defined(ACE_HAS_SECRET_SERVICE)
#include <libsecret/secret.h>
#endif
#endif

namespace acecode::web {
namespace {
#ifdef _WIN32
constexpr wchar_t target[] = L"ACECode/Desktop/refresh";
#elif defined(__APPLE__)
constexpr char service[] = "cc.acecode.desktop";
constexpr char account[] = "refresh";
#elif defined(ACE_HAS_SECRET_SERVICE)
const SecretSchema schema = {"cc.acecode.desktop", SECRET_SCHEMA_NONE,
                             {{"account", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}};
#endif
} // namespace

std::optional<std::string> load_desktop_refresh() {
#ifdef _WIN32
    PCREDENTIALW raw = nullptr;
    if (::CredReadW(target, CRED_TYPE_GENERIC, 0, &raw)) {
        std::unique_ptr<CREDENTIALW, decltype(&::CredFree)> value(raw, &::CredFree);
        if (raw->CredentialBlobSize)
            return std::string(reinterpret_cast<const char*>(raw->CredentialBlob), raw->CredentialBlobSize);
    } else if (::GetLastError() != ERROR_NOT_FOUND) {
        return std::nullopt;
    }
#elif defined(__APPLE__)
    UInt32 size = 0;
    void* data = nullptr;
    const auto status = SecKeychainFindGenericPassword(nullptr, sizeof(service)-1, service,
        sizeof(account)-1, account, &size, &data, nullptr);
    if (status == errSecSuccess) {
        const auto release = [](void* p) { SecKeychainItemFreeContent(nullptr, p); };
        std::unique_ptr<void, decltype(release)> holder(data, release);
        return std::string(static_cast<const char*>(data), size);
    }
    if (status != errSecItemNotFound) return std::nullopt;
#elif defined(ACE_HAS_SECRET_SERVICE)
    GError* error = nullptr;
    std::unique_ptr<char, decltype(&secret_password_free)> value(
        secret_password_lookup_sync(&schema, nullptr, &error, "account", "refresh", nullptr),
        &secret_password_free);
    if (error) {
        g_error_free(error);
        return std::nullopt;
    }
    if (value) return std::string(value.get());
#endif
    return std::string{};
}

bool save_desktop_refresh(const std::string& token) {
#ifdef _WIN32
    if (token.empty())
        return ::CredDeleteW(target, CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
    CREDENTIALW value{};
    value.Type = CRED_TYPE_GENERIC;
    value.Persist = CRED_PERSIST_LOCAL_MACHINE;
    value.TargetName = const_cast<wchar_t*>(target);
    value.CredentialBlobSize = static_cast<DWORD>(token.size());
    value.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(token.data()));
    return ::CredWriteW(&value, 0) != FALSE;
#elif defined(__APPLE__)
    SecKeychainItemRef raw = nullptr;
    auto status = SecKeychainFindGenericPassword(nullptr, sizeof(service)-1, service,
        sizeof(account)-1, account, nullptr, nullptr, &raw);
    if (status == errSecItemNotFound) {
        return token.empty() || SecKeychainAddGenericPassword(nullptr, sizeof(service)-1, service,
            sizeof(account)-1, account, token.size(), token.data(), nullptr) == errSecSuccess;
    }
    if (status != errSecSuccess) return false;
    std::unique_ptr<std::remove_pointer_t<SecKeychainItemRef>, decltype(&CFRelease)> item(raw, &CFRelease);
    return (token.empty() ? SecKeychainItemDelete(raw) :
        SecKeychainItemModifyAttributesAndData(raw, nullptr, token.size(), token.data())) == errSecSuccess;
#elif defined(ACE_HAS_SECRET_SERVICE)
    if (token.empty())
        return secret_password_clear_sync(&schema, nullptr, nullptr, "account", "refresh", nullptr);
    return secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, "ACECode Desktop",
                                      token.c_str(), nullptr, nullptr, "account", "refresh", nullptr);
#else
    return token.empty();
#endif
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
    const int fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return nullptr;
    for (int waited = 0; waited < wait_ms; waited += 100) {
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
            return std::shared_ptr<void>(new int(fd), [](void* held) {
                auto* descriptor = static_cast<int*>(held);
                ::flock(*descriptor, LOCK_UN);
                ::close(*descriptor);
                delete descriptor;
            });
        }
        if (errno != EWOULDBLOCK && errno != EINTR) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ::close(fd);
    return nullptr;
#endif
}
} // namespace acecode::web
