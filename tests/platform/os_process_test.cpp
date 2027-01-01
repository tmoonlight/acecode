// 覆盖 daemon 进程抽象(src/base/platform/process/os_process_windows.cpp)里
// spawn_detached 的句柄继承范围和参数编码。

#ifdef _WIN32

#include <gtest/gtest.h>

#include "platform/process/os_process.hpp"
#include "test_support/platform/inherited_file_probe.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <winternl.h>

#include <cstddef>
#include <string>
#include <vector>

namespace {

// 子进程实际收到的参数,按 UTF-16 读出来。读不到就是空的。
std::vector<std::wstring> arguments_of(HANDLE process) {
    using Query = NTSTATUS(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    const auto query = reinterpret_cast<Query>(reinterpret_cast<void*>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
    constexpr ULONG kCommandLine = 60; // ProcessCommandLineInformation,Windows 8.1 起。
    alignas(UNICODE_STRING) std::byte buffer[8192];
    ULONG used = 0;
    if (!query || query(process, kCommandLine, buffer, sizeof(buffer), &used) < 0) return {};
    const auto* text = reinterpret_cast<const UNICODE_STRING*>(buffer);
    const std::wstring line(text->Buffer, text->Length / sizeof(wchar_t));
    int count = 0;
    LPWSTR* list = ::CommandLineToArgvW(line.c_str(), &count);
    if (!list) return {};
    std::vector<std::wstring> arguments(list, list + count);
    ::LocalFree(list);
    return arguments;
}

} // namespace

TEST(OsProcess, DetachedChildReceivesUtf8ArgumentsUnchanged) {
    // 触发场景:在带中文的文件夹里运行 `acecode daemon`,文件夹经 --cwd 交给后台进程。
    // 期望:子进程按 UTF-16 读到的参数与传入的一致,空格、引号和结尾的反斜杠也不变。
    // 回归:CreateProcessA 把 UTF-8 按系统代码页再解一遍,后台进程收到「娴嬭瘯」这样的
    // 路径,报 --cwd path is not a directory,5 秒后提示启动失败。
    const auto pid = acecode::daemon::spawn_detached({
        acecode_test::idle_child_path(),
        u8"--cwd=N:\\测试 项目\\",
        u8"说\"好\"",
        "--port=12399",
        "",
    });
    ASSERT_NE(pid, 0);
    HANDLE child = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, static_cast<DWORD>(pid));
    ASSERT_NE(child, nullptr) << "error " << ::GetLastError();
    const auto arguments = arguments_of(child);
    ::TerminateProcess(child, 0);
    ::WaitForSingleObject(child, 5000);
    ::CloseHandle(child);

    ASSERT_EQ(arguments.size(), 5u);
    EXPECT_EQ(arguments[1], L"--cwd=N:\\测试 项目\\");
    EXPECT_EQ(arguments[2], L"说\"好\"");
    EXPECT_EQ(arguments[3], L"--port=12399");
    EXPECT_TRUE(arguments[4].empty());
}

TEST(OsProcess, DetachedChildDoesNotInheritUnrelatedOpenFiles) {
    // 触发场景:TUI / CLI 拉起后台 daemon 或桌面版(spawn_detached)的那一刻,别的线程正用
    // std::ifstream 读文件(MSVC 运行库打开的句柄默认可继承,且不允许别人删除 / 改名)。
    // 被拉起的进程是常驻的,比拉起它的进程活得久。
    // 期望:后台进程只拿到重定向用的 NUL;父进程关掉文件后马上就能给它改名。
    // 回归:CreateProcessA 以 bInheritHandles=TRUE 启动且没有限定句柄清单,后台进程把那一刻
    // 所有可继承句柄都带走。实际表现:即使拉起它的进程早已退出,这个文件也一直改不了名、
    // 删不掉,报「另一个程序正在使用此文件」(错误 32),直到后台进程退出。
    acecode_test::InheritedFileProbe probe("detached-inherit");
    ASSERT_TRUE(probe.reading());

    const auto pid = acecode::daemon::spawn_detached({acecode_test::idle_child_path()});
    ASSERT_NE(pid, 0);
    HANDLE child = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    ASSERT_NE(child, nullptr) << "error " << ::GetLastError();

    const int rename_error = probe.close_and_rename();
    // 子进程还在跑,改名的结果才说明问题:它要是已经退出,带走的句柄也跟着放了。
    EXPECT_EQ(::WaitForSingleObject(child, 0), static_cast<DWORD>(WAIT_TIMEOUT));
    EXPECT_EQ(rename_error, 0);

    ::TerminateProcess(child, 0);
    ::WaitForSingleObject(child, 5000);
    ::CloseHandle(child);
}

#endif
