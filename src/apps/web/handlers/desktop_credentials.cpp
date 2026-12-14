#include "desktop_credentials.hpp"
#include <memory>
#include <type_traits>

#ifdef _WIN32
#include <windows.h>
#include <wincred.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#elif defined(ACE_HAS_SECRET_SERVICE)
#include <libsecret/secret.h>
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

std::string load_desktop_refresh() {
#ifdef _WIN32
    PCREDENTIALW raw = nullptr;
    if (::CredReadW(target, CRED_TYPE_GENERIC, 0, &raw)) {
        std::unique_ptr<CREDENTIALW, decltype(&::CredFree)> value(raw, &::CredFree);
        if (raw->CredentialBlobSize)
            return {reinterpret_cast<const char*>(raw->CredentialBlob), raw->CredentialBlobSize};
    }
#elif defined(__APPLE__)
    UInt32 size = 0;
    void* data = nullptr;
    if (SecKeychainFindGenericPassword(nullptr, sizeof(service)-1, service, sizeof(account)-1,
                                       account, &size, &data, nullptr) == errSecSuccess) {
        const auto release = [](void* p) { SecKeychainItemFreeContent(nullptr, p); };
        std::unique_ptr<void, decltype(release)> holder(data, release);
        return {static_cast<const char*>(data), size};
    }
#elif defined(ACE_HAS_SECRET_SERVICE)
    std::unique_ptr<char, decltype(&secret_password_free)> value(
        secret_password_lookup_sync(&schema, nullptr, nullptr, "account", "refresh", nullptr),
        &secret_password_free);
    if (value) return value.get();
#endif
    return {};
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
} // namespace acecode::web
