// Opt-in Linux X11 fixture: observes and optionally exercises only its own window.
#include "computer_use/runtime.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
Display* g_display = nullptr;
bool g_quit = false;

void set_property(Window window, const char* name, Atom type, const void* data, int format, int count) {
    XChangeProperty(g_display, window, XInternAtom(g_display, name, False), type, format,
        PropModeReplace, static_cast<const unsigned char*>(data), count);
}

void pump(double seconds) {
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
    while (std::chrono::steady_clock::now() < deadline) {
        while (XPending(g_display)) {
            XEvent event{};
            XNextEvent(g_display, &event);
            if (event.type == ClientMessage && event.xclient.message_type == XInternAtom(g_display, "WM_PROTOCOLS", False))
                g_quit = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

int fail(const std::string& message) {
    std::cerr << message << '\n';
    return 1;
}
} // namespace

int main(int argc, char** argv) {
    bool observe_only = argc == 2 && std::string(argv[1]) == "--observe-owned-window";
    bool run_actions = argc == 2 && std::string(argv[1]) == "--run-owned-window";
    if (!observe_only && !run_actions)
        return fail("Usage: computer_use_native_linux_smoke --observe-owned-window | --run-owned-window");
    // This fixture explicitly exercises the X11 backend and binds assertions to
    // the XID from XCreateSimpleWindow. Keep it on X11 even when launched from
    // a KDE Wayland desktop session.
    unsetenv("WAYLAND_DISPLAY");
    setenv("XDG_SESSION_TYPE", "x11", 1);
    g_display = XOpenDisplay(nullptr);
    if (!g_display) return fail("No reachable X11 display; Linux smoke was not verified.");
    const int screen = DefaultScreen(g_display);
    const Window window = XCreateSimpleWindow(g_display, RootWindow(g_display, screen), 120, 120, 420, 300,
        0, BlackPixel(g_display, screen), WhitePixel(g_display, screen));
    XStoreName(g_display, window, "ACECode Computer Use Linux Fixture");
    const long pid = getpid();
    set_property(window, "_NET_WM_PID", XA_CARDINAL, &pid, 32, 1);
    const char klass[] = "AcecodeFixture\0AcecodeFixture\0";
    set_property(window, "WM_CLASS", XA_STRING, klass, 8, static_cast<int>(sizeof(klass) - 1));
    Atom protocol = XInternAtom(g_display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(g_display, window, &protocol, 1);
    XSelectInput(g_display, window, ExposureMask | StructureNotifyMask | KeyPressMask | ButtonPressMask);
    XMapWindow(g_display, window);
    XSync(g_display, False);
    const auto map_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    XWindowAttributes attributes{};
    do {
        pump(0.05);
        XGetWindowAttributes(g_display, window, &attributes);
    } while (attributes.map_state != IsViewable && std::chrono::steady_clock::now() < map_deadline);
    if (attributes.map_state != IsViewable) return fail("Owned fixture window did not become viewable.");

    acecode::computer_use::set_enabled(false);
    acecode::computer_use::set_enabled(true);
    if (!acecode::computer_use::enabled()) return fail("Linux Computer Use did not enable.");
    const auto listed = acecode::computer_use::execute("linux-smoke", {{"action", "list_windows"}});
    if (!listed.value("success", false)) return fail("list_windows failed: " + listed.dump());
    bool found = false;
    for (const auto& entry : listed["output"]["windows"])
        if (entry.value("id", 0UL) == static_cast<unsigned long>(window)) found = true;
    if (!found) return fail("Owned fixture window was not listed: " + listed.dump());

    const auto observed = acecode::computer_use::execute("linux-smoke",
        {{"action", "get_window_state"}, {"window", static_cast<unsigned long>(window)}});
    if (!observed.value("success", false)) return fail("get_window_state failed: " + observed.dump());
    if (!observed["output"].contains("observation_id") || !observed.value("attachments", nlohmann::json::array()).is_array())
        return fail("Observation did not return an observation id and attachments.");
    const auto observation_id = observed["output"]["observation_id"].get<std::string>();
    if (observed["attachments"].empty()) return fail("Observation returned no screenshot: " + observed.dump());
    const auto& geometry = observed["output"]["geometry"];
    const double x = geometry["width"].get<double>() / 2.0;
    const double y = geometry["height"].get<double>() / 2.0;

    if (run_actions) {
        const auto activated = acecode::computer_use::execute("linux-smoke",
            {{"action", "activate_window"}, {"window", static_cast<unsigned long>(window)}});
        if (!activated.value("success", false)) return fail("activate_window failed: " + activated.dump());
        const auto fresh = acecode::computer_use::execute("linux-smoke",
            {{"action", "get_window_state"}, {"window", static_cast<unsigned long>(window)}});
        if (!fresh.value("success", false)) return fail("fresh observation failed: " + fresh.dump());
        const auto click = acecode::computer_use::execute("linux-smoke",
            {{"action", "click"}, {"window", static_cast<unsigned long>(window)},
             {"observation_id", fresh["output"]["observation_id"]}, {"x", x}, {"y", y}});
        if (!click.value("success", false)) return fail("click failed: " + click.dump());
        pump(0.2);
    } else {
        const auto released = acecode::computer_use::execute("linux-smoke", {{"action", "release"}});
        if (!released.value("success", false)) return fail("release failed: " + released.dump());
        (void)observation_id;
    }
    XDestroyWindow(g_display, window);
    XSync(g_display, False);
    XCloseDisplay(g_display);
    std::cout << "Computer Use Linux owned-window smoke passed.\n";
    return 0;
}
