// Windows implementation of the daemon process abstraction. Symmetric with
// src/platform/process/os_process_posix.cpp; the entire file is guarded so it compiles
// to nothing on POSIX.
#ifdef _WIN32

#include "os_process.hpp"

#include "inherited_handles.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace acecode::daemon {

namespace {

// Quote one argv element per the CommandLineToArgvW rules. We need this
// because CreateProcess takes a single command line string, not an argv array.
std::wstring quote_arg(const std::wstring& s) {
    bool need_quotes = s.empty() || s.find_first_of(L" \t\"") != std::wstring::npos;
    if (!need_quotes) return s;

    std::wstring out;
    out.reserve(s.size() + 2);
    out.push_back(L'"');
    int backslashes = 0;
    for (wchar_t c : s) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            // Escape all backslashes preceding the quote, then the quote.
            for (int i = 0; i < backslashes * 2 + 1; ++i) out.push_back(L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            for (int i = 0; i < backslashes; ++i) out.push_back(L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    // Trailing backslashes: double them so the closing quote isn't escaped.
    for (int i = 0; i < backslashes * 2; ++i) out.push_back(L'\\');
    out.push_back(L'"');
    return out;
}

// 先转成 UTF-16 再加引号:GBK 的第二个字节可能正好是反斜杠。
std::wstring build_command_line(const std::vector<std::string>& argv) {
    std::wstring line;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) line.push_back(L' ');
        line += quote_arg(acecode::utf8_to_wide(argv[i]));
    }
    return line;
}

} // namespace

pid_t_compat current_pid() {
    return static_cast<pid_t_compat>(::GetCurrentProcessId());
}

pid_t_compat spawn_detached(const std::vector<std::string>& argv) {
    if (argv.empty()) return 0;

    // 参数是 UTF-8。CreateProcessA 会按系统代码页再解一遍,中文路径到子进程里就成了乱码。
    const std::wstring executable = acecode::utf8_to_wide(argv[0]);
    std::wstring command_line = build_command_line(argv);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE nul = ::CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                               OPEN_EXISTING, 0, nullptr);
    if (nul == INVALID_HANDLE_VALUE) nul = nullptr;

    // 被拉起的进程比调用方活得久:只让它继承 NUL。不限定的话,调用方此刻别的线程正开着
    // 的文件(运行库打开的句柄默认可继承)会被它一直占到退出。清单建不出来(含 NUL
    // 没打开)就不重定向、也不继承任何句柄。
    acecode::platform::InheritedHandleList inherited({nul});
    const bool redirect = inherited.ready();

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = redirect ? sizeof(si) : sizeof(si.StartupInfo);
    if (redirect) {
        si.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput  = nul;
        si.StartupInfo.hStdOutput = nul;
        si.StartupInfo.hStdError  = nul;
        si.lpAttributeList = inherited.attribute_list();
    }
    PROCESS_INFORMATION pi{};

    DWORD flags = DETACHED_PROCESS | CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP |
                  (redirect ? EXTENDED_STARTUPINFO_PRESENT : 0);
    BOOL ok = ::CreateProcessW(
        executable.c_str(),  // application name (absolute path)
        command_line.data(), // mutable command line
        nullptr,          // process security
        nullptr,          // thread security
        redirect ? TRUE : FALSE, // inherit only the NUL std handle listed above
        flags,
        nullptr,          // inherit environment
        nullptr,          // inherit cwd
        &si.StartupInfo,
        &pi);
    if (nul) ::CloseHandle(nul);
    if (!ok) {
        DWORD err = ::GetLastError();
        LOG_ERROR("[daemon] CreateProcess failed, GLE=" + std::to_string(err));
        return 0;
    }
    DWORD child_pid = pi.dwProcessId;
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return static_cast<pid_t_compat>(child_pid);
}

bool is_pid_alive(pid_t_compat pid) {
    if (pid <= 0) return false;
    HANDLE h = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                             FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    DWORD wait = ::WaitForSingleObject(h, 0);
    ::CloseHandle(h);
    return wait == WAIT_TIMEOUT; // signaled means already exited
}

bool terminate_pid(pid_t_compat pid, int wait_ms) {
    if (pid <= 0) return true;
    if (!is_pid_alive(pid)) return true;

    // Try a graceful break first. CTRL_BREAK_EVENT requires the target to be
    // in the same console process group; with CREATE_NEW_PROCESS_GROUP at
    // spawn time, that holds for our worker.
    ::GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, static_cast<DWORD>(pid));

    HANDLE h = ::OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!h) return !is_pid_alive(pid);

    DWORD wait = ::WaitForSingleObject(h, static_cast<DWORD>(wait_ms));
    bool exited = (wait == WAIT_OBJECT_0);
    if (!exited) {
        ::TerminateProcess(h, 1);
        ::WaitForSingleObject(h, 2000);
        exited = (::WaitForSingleObject(h, 0) == WAIT_OBJECT_0);
    }
    ::CloseHandle(h);
    // small grace period before re-checking via OpenProcess
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return !is_pid_alive(pid);
}

std::string current_executable_path() {
    char buf[MAX_PATH];
    DWORD n = ::GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return {};
    return std::string(buf, buf + n);
}

} // namespace acecode::daemon

#endif // _WIN32
