// 代理凭据存在 Windows 凭据管理器(当前用户,本机),目标名 ACECode/proxy/<host:port>。
// 不写 config.json、不进日志;密码按 UTF-8 字节存进 CredentialBlob。

#if _WIN32

#include "proxy_auth.hpp"
#include "utils/encoding.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincred.h>

#if defined(_MSC_VER)
#pragma comment(lib, "advapi32.lib")
#endif

#include <string>

namespace acecode::network {
namespace {

std::wstring target_name(const std::string& key) {
    return utf8_to_wide("ACECode/proxy/" + key);
}

} // namespace

std::optional<ProxyCredential> platform_load_proxy_credential(const std::string& key) {
    PCREDENTIALW raw = nullptr;
    if (!::CredReadW(target_name(key).c_str(), CRED_TYPE_GENERIC, 0, &raw) || !raw) {
        return std::nullopt;
    }
    ProxyCredential credential;
    if (raw->UserName) credential.username = wide_to_utf8(std::wstring(raw->UserName));
    if (raw->CredentialBlob && raw->CredentialBlobSize > 0) {
        credential.password.assign(reinterpret_cast<const char*>(raw->CredentialBlob),
                                   raw->CredentialBlobSize);
    }
    ::CredFree(raw);
    if (credential.username.empty()) return std::nullopt;
    return credential;
}

bool platform_save_proxy_credential(const std::string& key, const ProxyCredential& credential,
                                    std::string* error) {
    std::wstring target = target_name(key);
    std::wstring user = utf8_to_wide(credential.username);
    std::wstring comment = L"ACECode proxy sign-in";
    std::string blob = credential.password;
    CREDENTIALW cred = {};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = target.data();
    cred.UserName = user.data();
    cred.Comment = comment.data();
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(blob.data());
    cred.CredentialBlobSize = static_cast<DWORD>(blob.size());
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    if (!::CredWriteW(&cred, 0)) {
        if (error) *error = "Credential Manager error " + std::to_string(::GetLastError());
        return false;
    }
    return true;
}

bool platform_erase_proxy_credential(const std::string& key) {
    return ::CredDeleteW(target_name(key).c_str(), CRED_TYPE_GENERIC, 0) != FALSE;
}

} // namespace acecode::network

#endif // _WIN32
