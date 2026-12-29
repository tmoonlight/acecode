#include "linux_webkit_lazy.hpp"

#include "utils/logger.hpp"

#include <cstdlib>
#include <string>

#include <dlfcn.h>

namespace acecode::desktop {
namespace {

// 编译时用的头文件里带哪个执行脚本的函数,运行时的库就必须有哪个。
#if WEBKIT_CHECK_VERSION(2, 40, 0)
constexpr const char* kRequiredFunction = "webkit_web_view_evaluate_javascript";
#else
constexpr const char* kRequiredFunction = "webkit_web_view_run_javascript";
#endif

void* g_library = nullptr;

} // namespace

bool load_webkitgtk() {
    if (g_library) return true;
    // 两套只差所依赖的 libsoup,我们用到的函数相同,系统里有哪套就用哪套。
#if defined(ACECODE_DEEPIN)
    constexpr const char* names[] = {"libwebkit2gtk-4.0.so.37", "libwebkit2gtk-4.1.so.0"};
#else
    constexpr const char* names[] = {"libwebkit2gtk-4.1.so.0", "libwebkit2gtk-4.0.so.37"};
#endif
    for (const char* name : names) {
        void* library = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
        if (!library) {
            const char* reason = ::dlerror();
            LOG_INFO(std::string("[desktop] ") + (reason ? reason : name));
            continue;
        }
        if (::dlsym(library, kRequiredFunction)) {
            g_library = library;
            LOG_INFO(std::string("[desktop] loaded ") + name);
            return true;
        }
        LOG_WARN(std::string("[desktop] ") + name + " is too old");
        ::dlclose(library);
    }
    return false;
}

bool webkitgtk_loaded() { return g_library != nullptr; }

void* webkitgtk_function(const char* name) {
    // 库的依赖(JavaScriptCore)里的函数也从这里找得到。
    void* function = g_library ? ::dlsym(g_library, name) : nullptr;
    if (!function) {
        LOG_ERROR(std::string("[desktop] WebKitGTK function is not available: ") + name);
        std::abort();
    }
    return function;
}

} // namespace acecode::desktop
