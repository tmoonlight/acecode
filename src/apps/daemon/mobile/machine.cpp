#include "machine.hpp"
#include <ace_mobile/channel.hpp>
#include <filesystem>
#ifdef _WIN32
#include "utils/encoding.hpp"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <shlobj.h>
#include <vector>
#else
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ctime>
#ifndef __APPLE__
#include <fstream>
#endif
#endif

namespace acecode::daemon {
namespace {
#ifdef _WIN32
std::string installation() {
    wchar_t id[128] = {};
    DWORD size = sizeof(id);
    return ::RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Cryptography",L"MachineGuid",
                          RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,nullptr,id,&size) == ERROR_SUCCESS ? wide_to_utf8(id) : std::string();
}
std::string person() {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(),TOKEN_QUERY,&token)) return {};
    std::vector<unsigned char> data(SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER));
    DWORD size = 0;
    const bool known = ::GetTokenInformation(token,TokenUser,data.data(),static_cast<DWORD>(data.size()),&size) != 0;
    ::CloseHandle(token);
    LPWSTR text = nullptr;
    if (!known || !::ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid,&text)) return {};
    const auto sid = wide_to_utf8(text);
    ::LocalFree(text);
    return sid;
}
#else
std::string installation() {
#ifdef __APPLE__
    uuid_t id{};
    const timespec patience{1,0};
    return ::gethostuuid(id,&patience) == 0 ? std::string(reinterpret_cast<const char*>(id),sizeof(id)) : std::string();
#else
    for (const auto* mark : {"/.dockerenv","/run/.containerenv"}) if (::access(mark,F_OK) == 0) return {};
    std::string id;
    for (const auto* file : {"/etc/machine-id","/var/lib/dbus/machine-id"})
        if (id.size() != 32) std::getline(std::ifstream(file),id);
    return id.size() == 32 ? id : std::string();
#endif
}
std::string person() { return std::to_string(::getuid()); }
#endif
} // namespace

std::string machine_id() {
    const auto computer = installation(), user = person();
    if (computer.empty() || user.empty()) return {};
    return ace::mobile::digest("acecode computer\n" + computer + "\n" + user).substr(0,32);
}

std::string system_name() {
#ifdef _WIN32
    return "Windows";
#elif defined(__APPLE__)
    return "macOS";
#else
    return "Linux";
#endif
}

std::string machine_folder() {
#ifdef _WIN32
    PWSTR found = nullptr;
    const bool known = SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,nullptr,&found));
    const auto folder = known ? std::filesystem::path(found) / L"ACECode" : std::filesystem::path();
    ::CoTaskMemFree(found);
    if (!known) return {};
    std::error_code ec;
    std::filesystem::create_directories(folder,ec);
    return ec ? std::string() : folder.u8string();
#else
    // Not HOME: that is what somebody changes to run a second ACECode.
    const auto* user = ::getpwuid(::getuid());
    if (!user || !user->pw_dir || !*user->pw_dir) return {};
    const auto folder = std::filesystem::path(user->pw_dir) / ".acecode";
    return ::mkdir(folder.c_str(),0700) == 0 || std::filesystem::is_directory(folder) ? folder.string() : std::string();
#endif
}
} // namespace acecode::daemon
