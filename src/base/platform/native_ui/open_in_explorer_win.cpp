#ifdef _WIN32

#include "open_in_explorer_platform.hpp"

#include "utils/joining_thread.hpp"
#include "utils/scope_exit.hpp"
#include "utils/utf8_path.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <exdisp.h>
#include <oleauto.h>
#include <wrl/client.h>

#include <chrono>
#include <cwchar>
#include <set>
#include <string>
#include <thread>
#include <utility>

namespace fs = std::filesystem;

namespace acecode::desktop::detail {
namespace {

using Clock = std::chrono::steady_clock;
using Microsoft::WRL::ComPtr;

// x64 上 PIDLIST_ABSOLUTE 带 __unaligned 限定,unique_ptr 套不上,单独包一层。
class UniquePidl {
public:
    UniquePidl() noexcept = default;
    explicit UniquePidl(PIDLIST_ABSOLUTE pidl) noexcept : pidl_(pidl) {}
    UniquePidl(UniquePidl&& other) noexcept : pidl_(std::exchange(other.pidl_, nullptr)) {}
    UniquePidl& operator=(UniquePidl&& other) noexcept {
        if (this != &other) reset(std::exchange(other.pidl_, nullptr));
        return *this;
    }
    ~UniquePidl() { reset(); }

    void reset(PIDLIST_ABSOLUTE pidl = nullptr) noexcept {
        if (pidl_) ::CoTaskMemFree(pidl_);
        pidl_ = pidl;
    }
    PIDLIST_ABSOLUTE get() const noexcept { return pidl_; }
    explicit operator bool() const noexcept { return pidl_ != nullptr; }

private:
    PIDLIST_ABSOLUTE pidl_ = nullptr;
};

// 窗口通常 0.3–0.6 秒出现。到点还没有、但资源管理器已经建出了新窗口(只是还没显示)
// 时再多等一会,免得在慢机器上重复打开。
constexpr auto kWindowWait = std::chrono::milliseconds(2000);
constexpr auto kSlowWindowWait = std::chrono::milliseconds(6000);
constexpr auto kWindowPoll = std::chrono::milliseconds(50);
// 复用的旧窗口要再确认一次:用户刚点了关闭的窗口,这时可能还看得见。
constexpr auto kReusedWindowConfirm = std::chrono::milliseconds(200);

UniquePidl parse_shell_item(const fs::path& path) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(::SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr))) return {};
    return UniquePidl(pidl);
}

UniquePidl parent_item(PCIDLIST_ABSOLUTE item) {
    UniquePidl parent(::ILCloneFull(item));
    if (parent && !::ILRemoveLastID(parent.get())) parent.reset();
    return parent;
}

// 目录只能按 PIDL 打开,**不要**把路径文本交给 ShellExecute:旁边有同名的
// tool.bat / tool.exe 时,open "…\tool" 会运行那个程序而不是打开文件夹(实测)。
bool open_folder_item(PCIDLIST_ABSOLUTE folder) {
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_IDLIST | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"open";
    info.lpIDList = const_cast<LPITEMIDLIST>(
        static_cast<LPCITEMIDLIST>(folder));
    info.nShow = SW_SHOWNORMAL;
    return ::ShellExecuteExW(&info) != FALSE;
}

// 新起一个 explorer.exe,它再拉起独立的宿主进程放窗口,约 1 秒且宿主进程在窗口关闭后
// 不退出,所以只在 Shell 接口都失败时用。写全路径,不能让当前目录里的同名程序顶替。
bool launch_explorer_select(const fs::path& path, std::string& error) {
    wchar_t windows_dir[MAX_PATH]{};
    const UINT length = ::GetWindowsDirectoryW(windows_dir, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        error = "GetWindowsDirectory failed: " + std::to_string(::GetLastError());
        return false;
    }
    const std::wstring explorer = std::wstring(windows_dir) + L"\\explorer.exe";
    const std::wstring parameters = L"/select,\"" + path.wstring() + L"\"";
    const auto code = reinterpret_cast<intptr_t>(::ShellExecuteW(
        nullptr, L"open", explorer.c_str(), parameters.c_str(), windows_dir, SW_SHOWNORMAL));
    if (code > 32) return true;
    error = "ShellExecute failed: " + std::to_string(code);
    return false;
}

// 发出一次打开请求。成功时 shown_folder 是窗口里应该显示的文件夹。
bool request_open(const fs::path& path,
                  OpenInExplorerTargetKind kind,
                  UniquePidl& shown_folder,
                  std::string& error) {
    const UniquePidl item = parse_shell_item(path);
    UniquePidl parent;
    if (item) parent = parent_item(item.get());
    if (item && kind == OpenInExplorerTargetKind::Directory && open_folder_item(item.get())) {
        shown_folder.reset(::ILCloneFull(item.get()));
        return true;
    }
    // 与 Chromium / Electron 的 showItemInFolder 相同:请正在运行的资源管理器打开
    // 上级文件夹并选中它,文件夹已开着时复用那个窗口。
    if (item && SUCCEEDED(::SHOpenFolderAndSelectItems(item.get(), 0, nullptr, 0))) {
        shown_folder = std::move(parent);
        return true;
    }
    if (parent && open_folder_item(parent.get())) {
        shown_folder = std::move(parent);
        return true;
    }
    if (!launch_explorer_select(path, error)) return false;
    shown_folder = std::move(parent);
    return true;
}

bool same_folder(PCIDLIST_ABSOLUTE left, PCIDLIST_ABSOLUTE right) {
    if (::ILIsEqual(left, right)) return true;
    // 桌面、文档这些位置有两种 PIDL(库里的一种、磁盘路径的一种),再按路径比一次。
    PWSTR left_path = nullptr;
    PWSTR right_path = nullptr;
    const bool named = SUCCEEDED(::SHGetNameFromIDList(left, SIGDN_FILESYSPATH, &left_path)) &&
        SUCCEEDED(::SHGetNameFromIDList(right, SIGDN_FILESYSPATH, &right_path));
    const bool equal = named &&
        ::CompareStringOrdinal(left_path, -1, right_path, -1, TRUE) == CSTR_EQUAL;
    ::CoTaskMemFree(left_path);
    ::CoTaskMemFree(right_path);
    return equal;
}

bool shell_window_shows(IDispatch* dispatch, PCIDLIST_ABSOLUTE folder) {
    ComPtr<IServiceProvider> provider;
    ComPtr<IShellBrowser> browser;
    ComPtr<IShellView> view;
    ComPtr<IFolderView> folder_view;
    ComPtr<IPersistFolder2> persist;
    if (FAILED(dispatch->QueryInterface(IID_PPV_ARGS(provider.GetAddressOf()))) ||
        FAILED(provider->QueryService(SID_STopLevelBrowser,
                                      IID_PPV_ARGS(browser.GetAddressOf()))) ||
        FAILED(browser->QueryActiveShellView(view.GetAddressOf())) ||
        FAILED(view.As(&folder_view)) ||
        FAILED(folder_view->GetFolder(IID_PPV_ARGS(persist.GetAddressOf())))) {
        return false;
    }
    PIDLIST_ABSOLUTE current = nullptr;
    if (FAILED(persist->GetCurFolder(&current)) || !current) return false;
    const UniquePidl owned(current);
    return same_folder(owned.get(), folder);
}

// IShellWindows::FindWindowSW 在 Windows 11 上对资源管理器窗口一律返回 S_FALSE
// (实测路径 / PIDL 字节数组都一样),只能逐个窗口取当前文件夹比对。
// 几个窗口都开着这个文件夹时,前台那个优先。
HWND find_folder_window(IShellWindows* windows, PCIDLIST_ABSOLUTE folder) {
    long count = 0;
    if (FAILED(windows->get_Count(&count))) return nullptr;
    const HWND foreground = ::GetForegroundWindow();
    HWND found = nullptr;
    for (long i = 0; i < count; ++i) {
        VARIANT index;
        ::VariantInit(&index);
        index.vt = VT_I4;
        index.lVal = i;
        ComPtr<IDispatch> dispatch;
        if (FAILED(windows->Item(index, dispatch.GetAddressOf())) || !dispatch) continue;
        ComPtr<IWebBrowserApp> app;
        SHANDLE_PTR value = 0;
        if (FAILED(dispatch.As(&app)) || FAILED(app->get_HWND(&value)) || !value) continue;
        const HWND window = reinterpret_cast<HWND>(value);
        // 先看窗口还在不在:正在关闭的窗口不去取它的视图。
        if (!::IsWindowVisible(window) || !shell_window_shows(dispatch.Get(), folder)) continue;
        if (window == foreground) return window;
        if (!found) found = window;
    }
    return found;
}

// 打开前后各拍一次,用来判断「到底有没有窗口出来」。
struct WindowSnapshot {
    std::set<HWND> visible;   // 所有程序看得见的顶层窗口
    std::set<HWND> explorer;  // 资源管理器窗口,包括建出来还没显示的
};

BOOL CALLBACK collect_window(HWND window, LPARAM param) {
    auto& snapshot = *reinterpret_cast<WindowSnapshot*>(param);
    wchar_t class_name[32]{};
    ::GetClassNameW(window, class_name, 32);
    if (std::wcscmp(class_name, L"CabinetWClass") == 0) snapshot.explorer.insert(window);
    if (::IsWindowVisible(window) && ::GetWindowTextLengthW(window) > 0 &&
        (::GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0) {
        snapshot.visible.insert(window);
    }
    return TRUE;
}

WindowSnapshot take_snapshot() {
    WindowSnapshot snapshot;
    ::EnumWindows(collect_window, reinterpret_cast<LPARAM>(&snapshot));
    return snapshot;
}

bool has_new_window(const std::set<HWND>& before, const std::set<HWND>& now) {
    for (const HWND window : now) {
        if (before.count(window) == 0) return true;
    }
    return false;
}

struct WindowResult {
    bool appeared = false;
    HWND window = nullptr;  // 找得到显示目标文件夹的窗口时才有
};

WindowResult wait_for_window(PCIDLIST_ABSOLUTE folder,
                             const WindowSnapshot& before,
                             HWND foreground_before) {
    ComPtr<IShellWindows> windows;
    if (FAILED(::CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(windows.GetAddressOf())))) {
        return {true, nullptr};  // 没法核对,按已经打开处理
    }
    const auto started = Clock::now();
    for (;;) {
        const HWND window = folder ? find_folder_window(windows.Get(), folder) : nullptr;
        if (window) {
            if (before.explorer.count(window) == 0) return {true, window};
            std::this_thread::sleep_for(kReusedWindowConfirm);
            if (::IsWindow(window) && ::IsWindowVisible(window)) return {true, window};
        }
        const auto elapsed = Clock::now() - started;
        if (elapsed >= kWindowWait) {
            const WindowSnapshot now = take_snapshot();
            const HWND foreground = ::GetForegroundWindow();
            // 有些资源管理器窗口认不出它显示的文件夹;换过默认文件管理器(Directory
            // Opus 等)时则没有资源管理器窗口。前者看有没有新的资源管理器窗口,后者看
            // 新窗口有没有拿到前台。别的程序碰巧弹窗不算。
            for (const HWND window : now.visible) {
                if (before.visible.count(window) != 0) continue;
                if (window == foreground || now.explorer.count(window) != 0) {
                    return {true, nullptr};
                }
            }
            // 复用已有窗口的文件管理器只会换前台。原来的前台窗口自己关掉时前台也会
            // 换人,那不算有谁接手。
            if (foreground && foreground != foreground_before &&
                ::IsWindowVisible(foreground_before)) {
                return {true, nullptr};
            }
            if (!has_new_window(before.explorer, now.explorer) || elapsed >= kSlowWindowWait) {
                return {};
            }
        }
        std::this_thread::sleep_for(kWindowPoll);
    }
}

void raise_folder_window(HWND window) {
    if (::IsIconic(window)) ::ShowWindow(window, SW_RESTORE);
    ::BringWindowToTop(window);
    if (::SetForegroundWindow(window) && ::GetForegroundWindow() == window) return;
    // 本进程没有前台权(daemon / TUI 发起)时 SetForegroundWindow 会被拒。
    // TOPMOST 脉冲把它抬到普通窗口最上层后立刻撤销,不会让资源管理器一直置顶;
    // 用户自己设成置顶的窗口已经在最上层,不去碰它,免得撤掉用户的置顶。
    if ((::GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
        constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW;
        ::SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, flags);
        ::SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, flags);
    }
    ::SetForegroundWindow(window);
}

bool open_on_sta_thread(const fs::path& path,
                        OpenInExplorerTargetKind kind,
                        std::string& error) {
    const HRESULT com = ::CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    acecode::ScopeExit uninitialize([com] {
        if (SUCCEEDED(com)) ::CoUninitialize();
    });
    const HWND foreground_before = ::GetForegroundWindow();
    const WindowSnapshot before = take_snapshot();

    // 刚关掉这个文件夹的窗口就再打开时,资源管理器会回答成功却什么都不显示(实测)。
    // 所以没有窗口出来就再请求一次,还没有才算失败。
    for (int attempt = 0; attempt < 2; ++attempt) {
        // 只在本进程此刻持有前台权(Desktop 刚收到点击)时生效,下一次用户输入即失效。
        // 文件夹窗口可能落在任意一个 explorer.exe(Windows 11 会单开宿主进程),
        // 事先拿不到 PID,所以放行 ASFW_ANY。
        ::AllowSetForegroundWindow(ASFW_ANY);
        UniquePidl folder;
        if (!request_open(path, kind, folder, error)) return false;
        const WindowResult result = wait_for_window(folder.get(), before, foreground_before);
        if (!result.appeared) continue;
        const auto action = decide_file_manager_window_action(
            reinterpret_cast<std::uintptr_t>(foreground_before),
            reinterpret_cast<std::uintptr_t>(::GetForegroundWindow()),
            reinterpret_cast<std::uintptr_t>(result.window));
        if (action == FileManagerWindowAction::Raise) raise_folder_window(result.window);
        return true;
    }
    error = kNoFileManagerWindow;
    return false;
}

} // namespace

bool launch_file_manager(const fs::path& path,
                         OpenInExplorerTargetKind kind,
                         std::string& error) {
    // 调用方线程的 COM 状态不确定,Shell 接口要求 STA,
    // 所以在一个干净的 STA 线程上执行并等它结束。
    bool ok = false;
    std::string thread_error;
    {
        acecode::JoiningThread shell_thread([&ok, &thread_error, path, kind] {
            try {
                ok = open_on_sta_thread(path, kind, thread_error);
            } catch (const std::exception& e) {
                thread_error = e.what();
            } catch (...) {
                thread_error = "failed to open path in file manager";
            }
        });
    }
    if (!ok) error = thread_error;
    return ok;
}

bool file_manager_accepts_length(const fs::path& path) {
    return path.native().size() < MAX_PATH;
}

std::optional<fs::path> short_form_for_file_manager(const fs::path& path) {
    const std::wstring extended = acecode::to_extended_length_path(path).wstring();
    const DWORD needed = ::GetShortPathNameW(extended.c_str(), nullptr, 0);
    if (needed == 0) return std::nullopt;
    std::wstring buffer(needed, L'\0');
    const DWORD length = ::GetShortPathNameW(extended.c_str(), buffer.data(), needed);
    if (length == 0 || length >= needed) return std::nullopt;
    buffer.resize(length);
    constexpr const wchar_t* kUnc = L"\\\\?\\UNC\\";
    constexpr const wchar_t* kLocal = L"\\\\?\\";
    if (buffer.rfind(kUnc, 0) == 0) {
        buffer = L"\\\\" + buffer.substr(std::wcslen(kUnc));
    } else if (buffer.rfind(kLocal, 0) == 0) {
        buffer.erase(0, std::wcslen(kLocal));
    }
    fs::path result(buffer);
    if (!file_manager_accepts_length(result)) return std::nullopt;
    return result;
}

} // namespace acecode::desktop::detail

#endif // _WIN32
