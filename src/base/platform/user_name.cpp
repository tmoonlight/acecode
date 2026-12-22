#include "user_name.hpp"

#include <algorithm>
#include <utility>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  define SECURITY_WIN32
#  include <windows.h>
#  include <lm.h>
#  include <security.h>
#  include "utils/encoding.hpp"
#else
#  include "utils/encoding.hpp"
#  include <pwd.h>
#  include <unistd.h>
#endif

namespace acecode {
namespace {

using Names = std::pair<std::string, std::string>; // 显示名、登录名

#ifdef _WIN32

std::wstring account_text(EXTENDED_NAME_FORMAT format) {
    wchar_t text[512];
    ULONG size = 512;
    return GetUserNameExW(format, text, &size) ? std::wstring(text, size) : std::wstring{};
}

Names account_names() {
    const auto account = account_text(NameSamCompatible); // 电脑名\登录名 或 域\登录名
    const auto slash = account.find(L'\\');
    if (slash == std::wstring::npos) return {};
    const auto login = account.substr(slash + 1);
    std::wstring display;
    wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(computer, &size) && CompareStringOrdinal(account.c_str(), static_cast<int>(slash), computer, static_cast<int>(size), TRUE) == CSTR_EQUAL) {
        // 本机账户的显示名 GetUserNameEx 取不到。
        LPBYTE buffer = nullptr;
        if (NetUserGetInfo(nullptr, login.c_str(), 2, &buffer) == NERR_Success && buffer) {
            if (const auto* name = reinterpret_cast<const USER_INFO_2*>(buffer)->usri2_full_name) display = name;
        }
        if (buffer) NetApiBufferFree(buffer);
    } else {
        display = account_text(NameDisplay);
    }
    return {wide_to_utf8(display), wide_to_utf8(login)};
}

#else

Names account_names() {
    const passwd* user = getpwuid(getuid());
    if (!user) return {};
    std::string display = user->pw_gecos ? user->pw_gecos : "";
    display.erase(std::min(display.find(','), display.size())); // 后面是办公室、电话
    return {ensure_utf8(display), ensure_utf8(user->pw_name ? user->pw_name : "")};
}

#endif

} // namespace

std::string preferred_user_name(const std::string& display, const std::string& login) {
    for (const auto* name : {&display, &login}) {
        std::string out;
        for (const char c : *name) if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7F) out += c;
        while (!out.empty() && out.back() == ' ') out.pop_back();
        out.erase(0, std::min(out.find_first_not_of(' '), out.size()));
        if (!out.empty()) return out;
    }
    return "User";
}

const std::string& system_user_name() {
    static const std::string name = [] {
        const auto names = account_names();
        return preferred_user_name(names.first, names.second);
    }();
    return name;
}

} // namespace acecode
