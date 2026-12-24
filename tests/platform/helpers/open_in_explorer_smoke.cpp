// 真机冒烟:用真实资源管理器走一遍「打开文件夹」,核对窗口开在哪个文件夹、选中了几项。
// 会在当前桌面弹出窗口(只关自己弹出的),约 25 秒,不在 ctest 里;改了
// src/base/platform/native_ui/open_in_explorer*.cpp 之后手动跑一次。
// 开关窗口的节奏不要再加快:窗口出来 0.3 秒就关、关完立刻再开的压测里资源管理器崩溃
// 重启过一次(2026-12-24,只出现一次,没有单独查清原因)。

#include "platform/native_ui/open_in_explorer.hpp"
#include "utils/utf8_path.hpp"

#include <windows.h>
#include <shlobj.h>
#include <exdisp.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using acecode::path_to_utf8;
using acecode::desktop::OpenInExplorerFallback;
using Microsoft::WRL::ComPtr;

namespace {

BOOL CALLBACK collect(HWND window, LPARAM param) {
    wchar_t name[32]{};
    ::GetClassNameW(window, name, 32);
    if (std::wcscmp(name, L"CabinetWClass") == 0 && ::IsWindowVisible(window)) {
        reinterpret_cast<std::set<HWND>*>(param)->insert(window);
    }
    return TRUE;
}

std::set<HWND> explorer_windows() {
    std::set<HWND> out;
    ::EnumWindows(collect, reinterpret_cast<LPARAM>(&out));
    return out;
}

struct Shown {
    fs::path folder;
    int selected = -1;
};

Shown inspect(HWND window) {
    Shown out;
    ComPtr<IShellWindows> windows;
    if (FAILED(::CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(windows.GetAddressOf())))) {
        return out;
    }
    long count = 0;
    windows->get_Count(&count);
    for (long i = 0; i < count; ++i) {
        VARIANT index;
        ::VariantInit(&index);
        index.vt = VT_I4;
        index.lVal = i;
        ComPtr<IDispatch> dispatch;
        ComPtr<IWebBrowserApp> app;
        ComPtr<IServiceProvider> provider;
        ComPtr<IShellBrowser> browser;
        ComPtr<IShellView> view;
        ComPtr<IFolderView> folder_view;
        ComPtr<IPersistFolder2> persist;
        SHANDLE_PTR handle = 0;
        if (FAILED(windows->Item(index, &dispatch)) || !dispatch || FAILED(dispatch.As(&app)) ||
            FAILED(app->get_HWND(&handle)) || reinterpret_cast<HWND>(handle) != window ||
            FAILED(dispatch.As(&provider)) ||
            FAILED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(browser.GetAddressOf()))) ||
            FAILED(browser->QueryActiveShellView(&view)) || FAILED(view.As(&folder_view)) ||
            FAILED(folder_view->GetFolder(IID_PPV_ARGS(persist.GetAddressOf())))) {
            continue;
        }
        PIDLIST_ABSOLUTE item = nullptr;
        PWSTR name = nullptr;
        if (SUCCEEDED(persist->GetCurFolder(&item)) && item &&
            SUCCEEDED(::SHGetNameFromIDList(item, SIGDN_FILESYSPATH, &name))) {
            out.folder = name;
        }
        ::CoTaskMemFree(name);
        ::CoTaskMemFree(item);
        folder_view->ItemCount(SVGIO_SELECTION, &out.selected);
        return out;
    }
    return out;
}

struct Case {
    const char* name;
    std::string request;
    fs::path folder;   // 应该开在哪个文件夹
    int selected;      // 应该选中几项
    OpenInExplorerFallback fallback;
};

bool run(const Case& test) {
    const auto before = explorer_windows();
    const auto started = std::chrono::steady_clock::now();
    const auto result = acecode::desktop::open_path_in_file_manager(test.request);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    ::Sleep(500);
    Shown shown;
    int opened = 0;
    for (const HWND window : explorer_windows()) {
        if (before.count(window) != 0) continue;
        ++opened;
        shown = inspect(window);
        ::PostMessageW(window, WM_CLOSE, 0, 0);
    }
    std::error_code ec;
    const bool passed = result.ok && opened == 1 && result.fallback == test.fallback &&
        fs::equivalent(shown.folder, test.folder, ec) && shown.selected == test.selected;
    std::printf("[%s] %-16s %4lldms windows=%d folder=%s selected=%d %s\n",
                passed ? "pass" : "FAIL", test.name, static_cast<long long>(elapsed), opened,
                path_to_utf8(shown.folder).c_str(), shown.selected, result.error.c_str());
    std::fflush(stdout);
    ::Sleep(700);
    return passed;
}

// 用户关掉窗口后马上又点「打开文件夹」。这时资源管理器会回答成功却什么都不显示,
// 靠再请求一次补上。
bool run_reopen_right_after_close(const fs::path& folder) {
    bool passed = true;
    for (int round = 0; round < 3; ++round) {
        const auto before = explorer_windows();
        acecode::desktop::open_path_in_file_manager(path_to_utf8(folder));
        ::Sleep(1500);
        for (const HWND window : explorer_windows()) {
            if (before.count(window) == 0) ::PostMessageW(window, WM_CLOSE, 0, 0);
        }
        const auto result = acecode::desktop::open_path_in_file_manager(path_to_utf8(folder));
        ::Sleep(800);
        int opened = 0;
        for (const HWND window : explorer_windows()) {
            if (before.count(window) != 0) continue;
            ++opened;
            ::PostMessageW(window, WM_CLOSE, 0, 0);
        }
        const bool ok = result.ok && opened == 1;
        std::printf("[%s] reopen after close #%d windows=%d %s\n", ok ? "pass" : "FAIL",
                    round + 1, opened, result.error.c_str());
        std::fflush(stdout);
        passed = passed && ok;
        ::Sleep(1500);
    }
    return passed;
}

} // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const fs::path root = fs::temp_directory_path() /
        ("ace_open_smoke_" + std::to_string(::GetCurrentProcessId()));
    const fs::path normal = root / "normal dir";
    const fs::path file = normal / acecode::path_from_utf8("中文 文件,a&b%TEMP%'(1).txt");
    const fs::path twin = root / "tool";
    const fs::path marker = root / "RAN.txt";
    fs::create_directories(normal);
    fs::create_directories(twin);
    std::ofstream(file) << "x";
    std::ofstream(root / "tool.bat") << "@echo ran>\"%~dp0RAN.txt\"\r\n";
    fs::path deep = root;
    for (int i = 0; i < 6; ++i) deep /= std::string(45, static_cast<char>('a' + i));
    fs::create_directories(acecode::to_extended_length_path(deep));
    const auto deep_target = acecode::desktop::resolve_open_in_explorer_target(path_to_utf8(deep));

    const auto none = OpenInExplorerFallback::None;
    const auto missing = OpenInExplorerFallback::Missing;
    const std::vector<Case> cases{
        {"directory", path_to_utf8(normal), normal, 0, none},
        {"file", path_to_utf8(file), normal, 1, none},
        {"file with line", path_to_utf8(file) + ":12", normal, 1, none},
        {"deleted file", path_to_utf8(normal / "gone.txt"), normal, 0, missing},
        {"deleted folder", path_to_utf8(root / "gone" / "a" / "b.txt"), root, 0, missing},
        // 旁边有 tool.bat:必须打开文件夹,不能运行那个脚本。
        {"same-name script", path_to_utf8(twin), twin, 0, none},
        {"long path", path_to_utf8(deep), deep_target.path, 0, deep_target.fallback},
    };
    bool passed = true;
    for (const auto& test : cases) passed = run(test) && passed;
    passed = run_reopen_right_after_close(normal) && passed;
    if (fs::exists(marker)) {
        std::printf("[FAIL] the script next to the folder was executed\n");
        passed = false;
    }
    std::error_code ec;
    fs::remove_all(acecode::to_extended_length_path(root), ec);
    std::printf("%s\n", passed ? "all passed" : "FAILED");
    return passed ? 0 : 1;
}
