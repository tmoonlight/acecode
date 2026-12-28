#ifdef __APPLE__

// macOS 目录选择器 — 用 NSOpenPanel (Cocoa) 弹出原生文件夹选择对话框。
// 必须编译为 Objective-C++ (.mm),仅 Apple 平台编译。
// CMakeLists.txt 通过显式列举把此文件加入 acecode_testable。

#include "folder_picker.hpp"
#include "strings.hpp"
#include "utils/joining_thread.hpp"

#include <future>
#include <memory>
#include <optional>
#include <string>

#import <AppKit/AppKit.h>

namespace acecode::desktop {

namespace {
// Only accessed on the main thread. Skip queued panels during daemon shutdown.
bool cancelling_pickers = false;

void run_picker_on_main(dispatch_block_t work) {
    if ([NSThread isMainThread]) {
        work();
        return;
    }
    // runModal must leave the main dispatch queue free for the system panel
    // service. Only the requesting HTTP thread waits for the selection.
    // Shared by the requesting thread and the main loop until the panel closes.
    auto task = std::make_shared<std::packaged_task<void()>>(work);
    auto result = task->get_future();
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopDefaultMode, ^{
        @autoreleasepool {
            // Unlike the desktop shell, the daemon has no NSApplication.run.
            // Finish launching once so the panel handles input and accessibility.
            if (!NSApp) {
                NSApplication* app = [NSApplication sharedApplication];
                [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
                [app finishLaunching];
            }
            (*task)();
        }
    });
    CFRunLoopWakeUp(CFRunLoopGetMain());
    result.get();
}
} // namespace

int run_with_native_picker_loop(std::function<int()> run) {
    cancelling_pickers = false;
    std::packaged_task<int()> task(std::move(run));
    auto result = task.get_future();
    JoiningThread worker([task = std::move(task)]() mutable {
        task();
        dispatch_async(dispatch_get_main_queue(), ^{
            CFRunLoopStop(CFRunLoopGetMain());
        });
    });
    @autoreleasepool {
        CFRunLoopRun();
    }
    worker.join();
    cancelling_pickers = false;
    return result.get();
}

void cancel_native_pickers() {
    // Also run in the nested modal loop while the panel is waiting.
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
        cancelling_pickers = true;
        NSWindow* modal = NSApp.modalWindow;
        if ([modal isKindOfClass:[NSSavePanel class]]) [(NSSavePanel*)modal cancel:nil];
    });
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

std::optional<std::string> pick_folder(void* /* parent_window */) {
    // NSOpenPanel 必须在主线程上运行。
    // - desktop bridge 回调: 由 webview/webview 的 bind 机制 dispatch_async 到
    //   主线程,所以直接调用 runModal 启动嵌套 run loop,安全。
    // - daemon HTTP handler 在 Crow 线程池中，把弹窗交给主线程的事件循环。
    //
    // 注意: 不使用 beginSheetModalForWindow + dispatch_semaphore_wait —— 该
    // 组合在主线程上会死锁:semaphore wait 阻塞主线程,completion handler 也需
    // 要主线程来执行,导致永久等待。

    __block std::optional<std::string> result;

    dispatch_block_t work = ^{
        if (cancelling_pickers) return;
        // daemon 是无 bundle 的后台进程,默认 activation policy 是 Prohibited:
        // 窗口能创建但进程永远成不了 active app,NSOpenPanel 必然垫在浏览器
        // 窗口下面(webapp 兼容模式的实际报障)。修法是业界标准组合:
        //   1. 升级 policy 到 Accessory(不出现在 Dock,但允许拿前台)
        //   2. activate 当前进程
        //   3. 抬 panel 的 window level 并 orderFrontRegardless
        NSApplication* app = [NSApplication sharedApplication];
        if (app.activationPolicy == NSApplicationActivationPolicyProhibited) {
            [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        // macOS 14 起弃用但仍生效;后台进程没有"前台让渡"语境,新的 cooperative
        // [NSApp activate] 对这种场景反而不保证生效。
        [app activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop

        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseDirectories    = YES;
        panel.canChooseFiles          = NO;
        panel.allowsMultipleSelection = NO;
        panel.canCreateDirectories    = YES;
        const std::string title = std::string(
            native_string(DesktopStringId::FolderPickerTitle));
        const std::string prompt = std::string(
            native_string(DesktopStringId::FolderPickerPrompt));
        panel.title = [NSString stringWithUTF8String:title.c_str()];
        panel.prompt = [NSString stringWithUTF8String:prompt.c_str()];
        panel.level  = NSModalPanelWindowLevel;
        [panel orderFrontRegardless];

        if ([panel runModal] == NSModalResponseOK) {
            NSURL* url = panel.URL;
            if (url) {
                const char* path = url.fileSystemRepresentation;
                if (path) result = std::string(path);
            }
        }
    };

    run_picker_on_main(work);

    return result;
}

FolderPickOutcome pick_folder_outcome(void* parent_window) {
    // macOS:NSOpenPanel 是系统组件,不存在"选择器工具缺失"形态;
    // 取消与选中都由 pick_folder 表达,error 恒空。
    FolderPickOutcome outcome;
    outcome.path = pick_folder(parent_window);
    return outcome;
}

SaveFilePickOutcome pick_save_file_outcome(
    void* /* parent_window */,
    const std::string& suggested_filename,
    bool all_files) {
    __block SaveFilePickOutcome outcome;
    const bool theme_zip = suggested_filename.size() >= 4 &&
        suggested_filename.compare(suggested_filename.size() - 4, 4, ".zip") == 0;

    dispatch_block_t work = ^{
        if (cancelling_pickers) return;
        NSApplication* app = [NSApplication sharedApplication];
        if (app.activationPolicy == NSApplicationActivationPolicyProhibited) {
            [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [app activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop

        NSSavePanel* panel = [NSSavePanel savePanel];
        panel.canCreateDirectories = YES;
        panel.allowsOtherFileTypes = all_files ? YES : NO;
        panel.extensionHidden = NO;
        if (!all_files) panel.allowedFileTypes = theme_zip ? @[@"zip"] : @[@"md"];
        const std::string title = std::string(
            native_string(all_files ? DesktopStringId::FileSaveTitle : theme_zip ? DesktopStringId::ThemeExportSaveTitle : DesktopStringId::SessionExportSaveTitle));
        const std::string prompt = std::string(
            native_string(DesktopStringId::SessionExportSavePrompt));
        panel.title = [NSString stringWithUTF8String:title.c_str()];
        panel.prompt = [NSString stringWithUTF8String:prompt.c_str()];
        if (!suggested_filename.empty()) {
            panel.nameFieldStringValue = [NSString
                stringWithUTF8String:suggested_filename.c_str()];
        }
        panel.level = NSModalPanelWindowLevel;
        [panel orderFrontRegardless];

        if ([panel runModal] == NSModalResponseOK) {
            NSURL* url = panel.URL;
            const char* path = url ? url.fileSystemRepresentation : nullptr;
            if (path && *path) {
                outcome.path = std::string(path);
            } else {
                outcome.error = std::string(
                    native_string(all_files ? DesktopStringId::FileSaveFailed : theme_zip ? DesktopStringId::ThemeExportSaveFailed : DesktopStringId::SessionExportSaveFailed));
            }
        }
    };

    run_picker_on_main(work);
    return outcome;
}

std::optional<std::string> pick_save_file(
    void* parent_window,
    const std::string& suggested_filename) {
    return pick_save_file_outcome(parent_window, suggested_filename).path;
}

} // namespace acecode::desktop

#endif // __APPLE__
