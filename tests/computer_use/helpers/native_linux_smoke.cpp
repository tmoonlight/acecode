// Opt-in Linux X11 fixture: observes and optionally exercises only its own window.
#include "computer_use/runtime.hpp"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <atomic>
#include <chrono>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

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

using acecode::computer_use::execute;
using nlohmann::json;

std::vector<unsigned long> keyboard_map() {
    int low = 0, high = 0, width = 0;
    XDisplayKeycodes(g_display, &low, &high);
    KeySym* symbols = XGetKeyboardMapping(g_display, static_cast<KeyCode>(low), high - low + 1, &width);
    std::vector<unsigned long> result(symbols, symbols + (high - low + 1) * width);
    XFree(symbols);
    // The per-key width may grow after a change; compare only what is bound.
    std::vector<unsigned long> bound;
    for (int key = 0; key <= high - low; ++key)
        for (int column = 0; column < width; ++column)
            if (const auto symbol = result[static_cast<std::size_t>(key * width + column)]) {
                bound.push_back(static_cast<unsigned long>(low + key));
                bound.push_back(symbol);
            }
    return bound;
}

// Types into the owned window while a reader decodes the keys the way an
// ordinary application does. Returns the helper response and the received text.
struct Typed {
    json response;
    std::string text;
};
Typed type_and_read(Window window, XIC context, const std::string& text, int revoke_after_ms = 0) {
    const auto id = static_cast<unsigned long>(window);
    const auto activated = execute("linux-smoke", {{"action", "activate_window"}, {"window", id}});
    if (!activated.value("success", false)) return {activated, {}};
    const auto fresh = execute("linux-smoke", {{"action", "get_window_state"}, {"window", id}, {"include_text", false}});
    if (!fresh.value("success", false)) return {fresh, {}};
    Typed result;
    std::atomic<bool> done{false};
    std::thread sender([&] {
        result.response = execute("linux-smoke", {{"action", "type_text"}, {"window", id},
            {"observation_id", fresh["output"]["observation_id"]}, {"text", text}});
        done = true;
    });
    std::thread revoker([&] {
        if (!revoke_after_ms) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(revoke_after_ms));
        acecode::computer_use::release_session("linux-smoke");
    });
    auto quiet_since = std::chrono::steady_clock::now();
    while (!done || std::chrono::steady_clock::now() - quiet_since < std::chrono::milliseconds(200)) {
        while (XPending(g_display)) {
            XEvent event{};
            XNextEvent(g_display, &event);
            quiet_since = std::chrono::steady_clock::now();
            if (event.type == MappingNotify) XRefreshKeyboardMapping(&event.xmapping);
            if (event.type != KeyPress) continue;
            char buffer[32];
            KeySym symbol = 0;
            Status status = 0;
            const int count = Xutf8LookupString(context, &event.xkey, buffer, sizeof(buffer), &symbol, &status);
            if (count > 0) result.text.append(buffer, static_cast<std::size_t>(count));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    sender.join();
    revoker.join();
    return result;
}

int verify_typing(Window window) {
    std::setlocale(LC_ALL, "C.UTF-8");
    XSetLocaleModifiers("@im=none");
    XIM method = XOpenIM(g_display, nullptr, nullptr, nullptr);
    XIC context = method ? XCreateIC(method, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
        XNClientWindow, window, nullptr) : nullptr;
    if (!context) return fail("Could not create an input context.");
    const auto original = keyboard_map();
    // Plain, Shift, AltGr, other-layout, CJK and astral symbols in one string.
    const std::string sample = "aZ yz 09 @ \\ {} ~ \xE2\x82\xAC \xC3\x9F \xD1\x89\xD0\x99 \xE4\xB8\xAD \xF0\x9F\x98\x80 end";
    XkbDescPtr map = XkbGetMap(g_display, XkbAllClientInfoMask, XkbUseCoreKbd);
    int groups = 1;
    for (int key = map->min_key_code; key <= map->max_key_code; ++key)
        groups = std::max<int>(groups, XkbKeyNumGroups(map, key));
    XkbFreeKeyboard(map, 0, True);
    for (int group = 0; group < groups; ++group) {
        XkbLockGroup(g_display, XkbUseCoreKbd, static_cast<unsigned>(group));
        XSync(g_display, False);
        const auto typed = type_and_read(window, context, sample);
        if (!typed.response.value("success", false)) return fail("type_text failed: " + typed.response.dump());
        if (typed.text != sample)
            return fail("Layout group " + std::to_string(group) + " typed \"" + typed.text + "\", expected \"" + sample + "\"");
        if (keyboard_map() != original) return fail("Typing changed the keyboard map.");
    }
    XkbLockGroup(g_display, XkbUseCoreKbd, 0);
    XkbLockModifiers(g_display, XkbUseCoreKbd, LockMask, LockMask);
    XSync(g_display, False);
    const auto caps = type_and_read(window, context, "aZ 09 bY");
    XkbStateRec after{};
    XkbGetState(g_display, XkbUseCoreKbd, &after);
    XkbLockModifiers(g_display, XkbUseCoreKbd, LockMask, 0);
    XSync(g_display, False);
    if (caps.text != "aZ 09 bY") return fail("Caps Lock typed \"" + caps.text + "\"");
    if (!(after.locked_mods & LockMask)) return fail("Typing left Caps Lock switched off.");

    std::string unmapped;
    for (int i = 0; i < 2000; ++i) unmapped += "\xE4\xB8" + std::string(1, static_cast<char>(0x80 + i % 60));
    const auto revoked = type_and_read(window, context, unmapped, 700);
    if (revoked.response.value("success", false)) return fail("Revoked typing reported success.");
    if (revoked.text.empty()) return fail("Typing was revoked before it started; nothing was verified.");
    if (keyboard_map() != original) return fail("Revoking control left borrowed keycodes in the keyboard map.");

    const auto cut = type_and_read(window, context, std::string(6000, 'x'));
    const auto expected = "first " + std::to_string(cut.text.size()) + " of 6000";
    if (cut.response.value("error", "") != "input_incomplete" || cut.response.dump().find(expected) == std::string::npos)
        return fail("Long text: received " + std::to_string(cut.text.size()) + ", response " + cut.response.dump());
    XDestroyIC(context);
    XCloseIM(method);
    std::cout << "Verified typing in " << groups << " layout group(s), Caps Lock, revocation and the time limit.\n";
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    bool observe_only = argc == 2 && std::string(argv[1]) == "--observe-owned-window";
    bool run_actions = argc == 2 && std::string(argv[1]) == "--run-owned-window";
    const bool type_text = argc == 2 && std::string(argv[1]) == "--type-owned-window";
    if (!observe_only && !run_actions && !type_text)
        return fail("Usage: computer_use_native_linux_smoke --observe-owned-window | --run-owned-window | --type-owned-window");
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

    if (type_text) {
        if (const int result = verify_typing(window)) return result;
    } else if (run_actions) {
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
