#include "linux_kwin_bridge.hpp"

#if defined(__linux__) && defined(ACECODE_HAS_KWIN_WAYLAND)

#include "linux_kwin_protocol.hpp"
#include "kwin_fake_input_protocol.h"
#include "utils/joining_thread.hpp"

#include <dbus/dbus.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace acecode::computer_use::linux_x11 {
namespace {
constexpr Window kSyntheticWindowBase = 0x40000000u;
constexpr int kCaptureTimeoutMs = 5000;

struct CaptureMeta {
    std::uint32_t format = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    double scale = 1.0;
    std::string type;
};

struct PipeCaptureReader {
    int fd = -1;
    std::vector<unsigned char> raw;
    int error = 0;

    void run() {
        unsigned char buffer[65536];
        while (true) {
            const ssize_t count = ::read(fd, buffer, sizeof(buffer));
            if (count > 0) raw.insert(raw.end(), buffer, buffer + count);
            else if (count == 0) break;
            else if (errno != EINTR) { error = errno; break; }
        }
        ::close(fd);
    }
};

std::string variant_string(DBusMessageIter* variant) {
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_VARIANT) return {};
    DBusMessageIter inner;
    dbus_message_iter_recurse(variant, &inner);
    if (dbus_message_iter_get_arg_type(&inner) != DBUS_TYPE_STRING) return {};
    const char* value = nullptr;
    dbus_message_iter_get_basic(&inner, &value);
    return value ? clean_utf8(value) : std::string{};
}

bool variant_double(DBusMessageIter* variant, double& out) {
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_VARIANT) return false;
    DBusMessageIter inner;
    dbus_message_iter_recurse(variant, &inner);
    const int type = dbus_message_iter_get_arg_type(&inner);
    if (type == DBUS_TYPE_DOUBLE) {
        dbus_message_iter_get_basic(&inner, &out);
        return true;
    }
    if (type == DBUS_TYPE_INT32) {
        dbus_int32_t value = 0;
        dbus_message_iter_get_basic(&inner, &value);
        out = value;
        return true;
    }
    if (type == DBUS_TYPE_UINT32) {
        dbus_uint32_t value = 0;
        dbus_message_iter_get_basic(&inner, &value);
        out = value;
        return true;
    }
    if (type == DBUS_TYPE_INT64) {
        dbus_int64_t value = 0;
        dbus_message_iter_get_basic(&inner, &value);
        out = static_cast<double>(value);
        return true;
    }
    if (type == DBUS_TYPE_UINT64) {
        dbus_uint64_t value = 0;
        dbus_message_iter_get_basic(&inner, &value);
        out = static_cast<double>(value);
        return true;
    }
    return false;
}

bool variant_uint(DBusMessageIter* variant, std::uint32_t& out) {
    double value = 0;
    if (!variant_double(variant, value)) return false;
    out = static_cast<std::uint32_t>(value);
    return true;
}

void append_bool_variant(DBusMessageIter* dict, const char* key, bool value) {
    DBusMessageIter entry;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    DBusMessageIter variant;
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &variant);
    const dbus_bool_t boolean = value ? TRUE : FALSE;
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &boolean);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

DBusMessage* call_dbus(DBusConnection* connection, DBusMessage* message, int timeout_ms,
                       std::string& error_message) {
    if (!connection || !message) return nullptr;
    DBusError error;
    dbus_error_init(&error);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(connection, message, timeout_ms, &error);
    if (error.message || error.name) {
        error_message = error.message ? error.message : error.name;
        dbus_error_free(&error);
    }
    dbus_message_unref(message);
    if (!reply) return nullptr;
    if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
        error_message = dbus_message_get_error_name(reply);
        dbus_message_unref(reply);
        return nullptr;
    }
    return reply;
}

std::vector<unsigned char> decode_capture_rgba(const std::vector<unsigned char>& raw,
                                               const CaptureMeta& meta, std::string& error) {
    if (meta.type != "raw") {
        error = "KWin ScreenShot2 returned an unsupported capture type.";
        return {};
    }
    const auto width = meta.width;
    const auto height = meta.height;
    if (width == 0 || height == 0 || width > 16384 || height > 16384 ||
        static_cast<std::uint64_t>(meta.stride) * height > raw.size()) {
        error = "KWin ScreenShot2 returned unexpected image dimensions.";
        return {};
    }
    int bytes_per_pixel = 0;
    switch (meta.format) {
    case 4: case 5: case 6: case 16: case 17: case 18: bytes_per_pixel = 4; break;
    case 13: bytes_per_pixel = 3; break;
    default:
        error = "KWin ScreenShot2 returned an unsupported QImage format.";
        return {};
    }
    if (meta.stride < width * static_cast<std::uint32_t>(bytes_per_pixel)) {
        error = "KWin ScreenShot2 returned a short image stride.";
        return {};
    }
    std::vector<unsigned char> rgba(static_cast<std::size_t>(width) * height * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        const auto* row = raw.data() + static_cast<std::size_t>(y) * meta.stride;
        auto* destination = rgba.data() + static_cast<std::size_t>(y) * width * 4;
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto* source = row + static_cast<std::size_t>(x) * bytes_per_pixel;
            unsigned char red = 0, green = 0, blue = 0;
            if (meta.format == 16 || meta.format == 17 || meta.format == 18) {
                red = source[0]; green = source[1]; blue = source[2];
                if (meta.format == 18) {
                    const unsigned alpha = source[3];
                    if (alpha && alpha < 255) {
                        red = static_cast<unsigned char>(std::min(255U, red * 255U / alpha));
                        green = static_cast<unsigned char>(std::min(255U, green * 255U / alpha));
                        blue = static_cast<unsigned char>(std::min(255U, blue * 255U / alpha));
                    }
                }
            } else if (meta.format == 13) {
                red = source[0]; green = source[1]; blue = source[2];
            } else {
                // QImage::Format_RGB32 / ARGB32 / ARGB32_Premultiplied use
                // native 0xAARRGGBB pixels. All supported desktops are little endian.
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
                blue = source[0]; green = source[1]; red = source[2];
#else
                red = source[1]; green = source[2]; blue = source[3];
#endif
            }
            destination[x * 4] = red;
            destination[x * 4 + 1] = green;
            destination[x * 4 + 2] = blue;
            destination[x * 4 + 3] = 255;
        }
    }
    return rgba;
}
} // namespace

struct KWinBridge::Impl {
    struct TrackedWindow {
        Impl* owner = nullptr;
        org_kde_plasma_window* proxy = nullptr;
        std::string uuid;
        std::string title;
        std::string app_id;
        std::uint32_t pid = 0;
        std::uint32_t state = 0;
        Rect rect{};
        Rect client_rect{};
        bool has_geometry = false;
        bool has_client_geometry = false;
        bool initial = false;
        bool unmapped = false;
    };

    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    org_kde_plasma_window_management* pwm = nullptr;
    org_kde_kwin_fake_input* fake = nullptr;
    std::uint32_t pwm_version = 0;
    std::uint32_t fake_version = 0;
    DBusConnection* bus = nullptr;
    bool initialized = false;
    bool ok = false;
    std::vector<std::unique_ptr<TrackedWindow>> windows;
    std::unordered_map<Window, std::string> id_to_uuid;
    std::unordered_map<std::string, Window> uuid_to_id;
    Clock::time_point last_window_add{};

    ~Impl() { cleanup(); }

    void cleanup() {
        for (auto& window : windows) {
            if (window->proxy) org_kde_plasma_window_destroy(window->proxy);
            window->proxy = nullptr;
        }
        windows.clear();
        if (fake) {
            if (fake_version >= 5) org_kde_kwin_fake_input_destroy(fake);
            fake = nullptr;
        }
        org_kde_plasma_window_management_destroy(pwm);
        pwm = nullptr;
        if (registry) { wl_registry_destroy(registry); registry = nullptr; }
        if (display) { wl_display_disconnect(display); display = nullptr; }
        if (bus) { dbus_connection_close(bus); dbus_connection_unref(bus); bus = nullptr; }
    }

    Window id_for_uuid(const std::string& uuid) {
        if (const auto found = uuid_to_id.find(uuid); found != uuid_to_id.end()) return found->second;
        // Derive the synthetic id from the KWin UUID so ids stay stable across
        // helper restarts (each agent turn starts a new helper process).
        std::uint32_t hash = 2166136261u;
        for (const unsigned char byte : uuid) {
            hash ^= byte;
            hash *= 16777619u;
        }
        Window id = kSyntheticWindowBase | (hash & 0x3fffffffu);
        while (id_to_uuid.count(id) && id_to_uuid.at(id) != uuid)
            id = kSyntheticWindowBase | (((id - kSyntheticWindowBase) + 1u) & 0x3fffffffu);
        uuid_to_id.emplace(uuid, id);
        id_to_uuid.emplace(id, uuid);
        return id;
    }

    WindowInfo info_for(TrackedWindow& window) {
        WindowInfo info;
        info.id = id_for_uuid(window.uuid);
        info.uuid = window.uuid;
        info.pid = static_cast<pid_t>(window.pid);
        info.process_start = process_start(info.pid);
        info.executable = process_executable(info.pid);
        info.app = info.executable.empty() ? (window.app_id.empty() ? "unknown" : window.app_id) : info.executable;
        info.title = clean_utf8(window.title);
        info.rect = window.rect;
        if (window.has_client_geometry) info.client_rect = window.client_rect;
        info.minimized = (window.state & ORG_KDE_PLASMA_WINDOW_STATE_MINIMIZED) != 0;
        return info;
    }

    TrackedWindow* find_by_uuid(const std::string& uuid) {
        for (auto& window : windows)
            if (window->uuid == uuid && !window->unmapped) return window.get();
        return nullptr;
    }

    TrackedWindow* find_by_proxy(org_kde_plasma_window* proxy) {
        for (auto& window : windows)
            if (window->proxy == proxy) return window.get();
        return nullptr;
    }

    void add_window_with_uuid(const std::string& uuid) {
        if (uuid.empty() || find_by_uuid(uuid)) return;
        if (!pwm) return;
        org_kde_plasma_window* proxy = org_kde_plasma_window_management_get_window_by_uuid(pwm, uuid.c_str());
        if (!proxy) return;
        auto window = std::make_unique<TrackedWindow>();
        window->owner = this;
        window->proxy = proxy;
        window->uuid = uuid;
        last_window_add = Clock::now();
        windows.push_back(std::move(window));
        static const org_kde_plasma_window_listener listener{
            on_title, on_app_id, on_state, on_virtual_desktop, on_icon_name, on_unmapped,
            on_initial_state, on_parent, on_geometry, on_icon_changed, on_pid,
            on_virtual_desktop_entered, on_virtual_desktop_left, on_application_menu,
            on_activity_entered, on_activity_left, on_resource_name_changed, on_client_geometry};
        org_kde_plasma_window_add_listener(proxy, &listener, windows.back().get());
    }

    static void on_title(void* data, org_kde_plasma_window*, const char* title) {
        auto* window = static_cast<TrackedWindow*>(data);
        window->title = title ? clean_utf8(title) : std::string{};
    }
    static void on_app_id(void* data, org_kde_plasma_window*, const char* app_id) {
        auto* window = static_cast<TrackedWindow*>(data);
        window->app_id = app_id ? clean_utf8(app_id) : std::string{};
    }
    static void on_state(void* data, org_kde_plasma_window*, uint32_t state) {
        static_cast<TrackedWindow*>(data)->state = state;
    }
    static void on_virtual_desktop(void*, org_kde_plasma_window*, int32_t) {}
    static void on_icon_name(void*, org_kde_plasma_window*, const char*) {}
    static void on_unmapped(void* data, org_kde_plasma_window*) {
        static_cast<TrackedWindow*>(data)->unmapped = true;
    }
    static void on_initial_state(void* data, org_kde_plasma_window*) {
        static_cast<TrackedWindow*>(data)->initial = true;
    }
    static void on_parent(void*, org_kde_plasma_window*, org_kde_plasma_window*) {}
    static void on_geometry(void* data, org_kde_plasma_window*, int32_t x, int32_t y,
                            uint32_t width, uint32_t height) {
        auto* window = static_cast<TrackedWindow*>(data);
        window->rect = {x, y, x + static_cast<int>(width), y + static_cast<int>(height)};
        window->has_geometry = valid_rect(window->rect);
    }
    static void on_icon_changed(void*, org_kde_plasma_window*) {}
    static void on_pid(void* data, org_kde_plasma_window*, uint32_t pid) {
        static_cast<TrackedWindow*>(data)->pid = pid;
    }
    static void on_virtual_desktop_entered(void*, org_kde_plasma_window*, const char*) {}
    static void on_virtual_desktop_left(void*, org_kde_plasma_window*, const char*) {}
    static void on_application_menu(void*, org_kde_plasma_window*, const char*, const char*) {}
    static void on_activity_entered(void*, org_kde_plasma_window*, const char*) {}
    static void on_activity_left(void*, org_kde_plasma_window*, const char*) {}
    static void on_resource_name_changed(void*, org_kde_plasma_window*, const char*) {}
    static void on_client_geometry(void* data, org_kde_plasma_window*, int32_t x, int32_t y,
                                   uint32_t width, uint32_t height) {
        auto* window = static_cast<TrackedWindow*>(data);
        window->client_rect = {x, y, x + static_cast<int>(width), y + static_cast<int>(height)};
        window->has_client_geometry = valid_rect(window->client_rect);
    }

    static void on_global(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
        auto* self = static_cast<Impl*>(data);
        if (std::strcmp(interface, org_kde_plasma_window_management_interface.name) == 0 && !self->pwm) {
            const std::uint32_t bound = std::min<std::uint32_t>(version, 18);
            self->pwm = static_cast<org_kde_plasma_window_management*>(
                wl_registry_bind(registry, name, &org_kde_plasma_window_management_interface, bound));
            self->pwm_version = bound;
            if (self->pwm) {
                static const org_kde_plasma_window_management_listener listener{
                    on_show_desktop, on_window_legacy, on_stacking, on_stacking_uuids, on_window_with_uuid,
                    on_stacking_order_changed_2};
                org_kde_plasma_window_management_add_listener(self->pwm, &listener, self);
            }
        } else if (std::strcmp(interface, org_kde_kwin_fake_input_interface.name) == 0 && !self->fake) {
            const std::uint32_t bound = std::min<std::uint32_t>(version, 6);
            self->fake = static_cast<org_kde_kwin_fake_input*>(
                wl_registry_bind(registry, name, &org_kde_kwin_fake_input_interface, bound));
            self->fake_version = bound;
        }
    }
    static void on_global_remove(void*, wl_registry*, uint32_t) {}
    static void on_show_desktop(void*, org_kde_plasma_window_management*, uint32_t) {}
    static void on_window_legacy(void*, org_kde_plasma_window_management*, uint32_t) {}
    static void on_stacking(void*, org_kde_plasma_window_management*, wl_array*) {}
    static void on_stacking_uuids(void*, org_kde_plasma_window_management*, const char*) {}
    static void on_window_with_uuid(void* data, org_kde_plasma_window_management*, uint32_t, const char* uuid) {
        auto* self = static_cast<Impl*>(data);
        if (uuid) self->add_window_with_uuid(uuid);
    }
    static void on_stacking_order_changed_2(void*, org_kde_plasma_window_management*) {}

    void refresh_events() {
        if (!display) return;
        while (wl_display_dispatch_pending(display) > 0) {}
        if (wl_display_roundtrip(display) < 0) {
            ok = false;
            return;
        }
    }

    bool initialize() {
        if (initialized) return ok;
        initialized = true;
        const char* wayland = std::getenv("WAYLAND_DISPLAY");
        const char* session = std::getenv("XDG_SESSION_TYPE");
        if (!wayland || !*wayland) return false;
        if (session && std::string(session) == "x11") return false;
        display = wl_display_connect(nullptr);
        if (!display) return false;
        registry = wl_display_get_registry(display);
        if (!registry) return false;
        static const wl_registry_listener registry_listener{on_global, on_global_remove};
        wl_registry_add_listener(registry, &registry_listener, this);
        refresh_events();
        refresh_events();
        if (!pwm || !fake || pwm_version < 13 || fake_version < 6) return false;
        org_kde_kwin_fake_input_authenticate(fake, "acecode-computer-use",
            "control desktop windows and input for Computer Use");
        wl_display_flush(display);

        DBusError error;
        dbus_error_init(&error);
        bus = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
        if (!bus || dbus_error_is_set(&error)) {
            if (error.message || error.name) dbus_error_free(&error);
            return false;
        }
        dbus_connection_set_exit_on_disconnect(bus, FALSE);
        dbus_error_init(&error);
        const dbus_bool_t has_owner = dbus_bus_name_has_owner(bus, "org.kde.KWin", &error);
        if (!has_owner || dbus_error_is_set(&error)) {
            if (error.message || error.name) dbus_error_free(&error);
            return false;
        }

        const auto deadline = Clock::now() + std::chrono::milliseconds(350);
        while (Clock::now() < deadline) {
            refresh_events();
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        refresh_events();
        ok = true;
        return ok;
    }

    void activate(const WindowInfo& info) {
        auto* window = find_by_uuid(info.uuid);
        if (!window || !window->proxy)
            throw Error("window_unavailable", "The selected window is no longer available.");
        const std::uint32_t flags = ORG_KDE_PLASMA_WINDOW_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_STATE_MINIMIZED;
        const std::uint32_t state = ORG_KDE_PLASMA_WINDOW_STATE_ACTIVE;
        const auto deadline = Clock::now() + std::chrono::seconds(2);
        auto next_request = Clock::now();
        do {
            if (Clock::now() >= next_request) {
                org_kde_plasma_window_set_state(window->proxy, flags, state);
                wl_display_flush(display);
                next_request = Clock::now() + std::chrono::milliseconds(180);
            }
            refresh_events();
            window = find_by_uuid(info.uuid);
            if (!window || !window->proxy)
                throw Error("window_unavailable", "The selected window closed during activation.");
            if ((window->state & ORG_KDE_PLASMA_WINDOW_STATE_ACTIVE) &&
                !(window->state & ORG_KDE_PLASMA_WINDOW_STATE_MINIMIZED) && !window->unmapped)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (Clock::now() < deadline);
        throw Error("activation_failed",
            "The Wayland compositor did not focus the requested window. Activate it manually and observe again.");
    }

    KWinCaptureResult capture(const WindowInfo& info, const std::string&, std::size_t) {
        std::string error_message;
        if (!bus) throw Error("capture_unavailable", "KWin ScreenShot2 is unavailable.");
        int fds[2] = {-1, -1};
        if (pipe2(fds, O_CLOEXEC) != 0)
            throw Error("capture_unavailable", "Could not create a screenshot pipe.");
        auto reader_state = std::make_shared<PipeCaptureReader>();
        reader_state->fd = fds[0];
        acecode::JoiningThread reader([state = reader_state] { state->run(); });
        DBusMessage* message = dbus_message_new_method_call("org.kde.KWin.ScreenShot2",
            "/org/kde/KWin/ScreenShot2", "org.kde.KWin.ScreenShot2", "CaptureWindow");
        if (!message) {
            ::close(fds[1]);
            reader.join();
            throw Error("capture_unavailable", "Could not prepare a KWin screenshot request.");
        }
        DBusMessageIter root;
        dbus_message_iter_init_append(message, &root);
        const char* handle = info.uuid.c_str();
        dbus_message_iter_append_basic(&root, DBUS_TYPE_STRING, &handle);
        DBusMessageIter options;
        dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{sv}", &options);
        append_bool_variant(&options, "include-shadow", false);
        append_bool_variant(&options, "include-decoration", true);
        append_bool_variant(&options, "include-cursor", false);
        dbus_message_iter_close_container(&root, &options);
        dbus_message_iter_append_basic(&root, DBUS_TYPE_UNIX_FD, &fds[1]);
        DBusMessage* reply = call_dbus(bus, message, kCaptureTimeoutMs, error_message);
        ::close(fds[1]);
        reader.join();
        if (!reply) {
            throw Error("capture_unavailable",
                error_message.empty() ? "KWin ScreenShot2 capture failed." : error_message);
        }
        CaptureMeta meta;
        DBusMessageIter iterator;
        if (dbus_message_iter_init(reply, &iterator) && dbus_message_iter_get_arg_type(&iterator) == DBUS_TYPE_ARRAY) {
            DBusMessageIter dict;
            dbus_message_iter_recurse(&iterator, &dict);
            while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter entry;
                dbus_message_iter_recurse(&dict, &entry);
                const char* key = nullptr;
                if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING)
                    dbus_message_iter_get_basic(&entry, &key);
                dbus_message_iter_next(&entry);
                if (key) {
                    const std::string name(key);
                    if (name == "type") meta.type = variant_string(&entry);
                    else if (name == "format") variant_uint(&entry, meta.format);
                    else if (name == "width") variant_uint(&entry, meta.width);
                    else if (name == "height") variant_uint(&entry, meta.height);
                    else if (name == "stride") variant_uint(&entry, meta.stride);
                    else if (name == "scale") variant_double(&entry, meta.scale);
                }
                dbus_message_iter_next(&dict);
            }
        }
        dbus_message_unref(reply);
        if (reader_state->error)
            throw Error("capture_unavailable", "Could not read the KWin screenshot data.");
        std::string decode_error;
        auto rgba = decode_capture_rgba(reader_state->raw, meta, decode_error);
        if (rgba.empty())
            throw Error("capture_unavailable", decode_error.empty() ? "KWin screenshot decode failed." : decode_error);
        return {static_cast<int>(meta.width), static_cast<int>(meta.height), std::move(rgba)};
    }
};

KWinBridge::KWinBridge() : impl_(std::make_unique<Impl>()) {}
KWinBridge::~KWinBridge() = default;

bool KWinBridge::initialize() { return impl_->initialize(); }
bool KWinBridge::ok() const { return impl_->ok; }
void KWinBridge::tick() {
    if (!impl_->display) return;
    while (wl_display_dispatch_pending(impl_->display) > 0) {}
    wl_display_flush(impl_->display);
}
void KWinBridge::refresh() { impl_->refresh_events(); }

std::vector<WindowInfo> KWinBridge::list_windows() {
    refresh();
    std::vector<WindowInfo> result;
    for (auto& window : impl_->windows) {
        if (window->unmapped || !window->has_geometry || window->initial == false) continue;
        if (window->pid == 0) continue;
        auto info = impl_->info_for(*window);
        if (valid_rect(info.rect)) result.push_back(std::move(info));
    }
    return result;
}

std::optional<WindowInfo> KWinBridge::find_window(Window id) {
    refresh();
    const auto found = impl_->id_to_uuid.find(id);
    if (found == impl_->id_to_uuid.end()) return std::nullopt;
    auto* window = impl_->find_by_uuid(found->second);
    if (!window || !window->has_geometry) return std::nullopt;
    return impl_->info_for(*window);
}

std::optional<WindowInfo> KWinBridge::active_window() {
    refresh();
    for (auto& window : impl_->windows) {
        if (window->unmapped || !window->has_geometry || window->initial == false) continue;
        if (window->state & ORG_KDE_PLASMA_WINDOW_STATE_ACTIVE)
            return impl_->info_for(*window);
    }
    return std::nullopt;
}

void KWinBridge::activate(const WindowInfo& window) { impl_->activate(window); }
KWinCaptureResult KWinBridge::capture_window(const WindowInfo& window,
                                             const std::string& observation_id, std::size_t index) {
    return impl_->capture(window, observation_id, index);
}
void KWinBridge::mouse_move(int x, int y) {
    if (!impl_->fake) throw Error("input_unavailable", "The KWin fake-input interface is unavailable.");
    org_kde_kwin_fake_input_pointer_motion_absolute(impl_->fake, wl_fixed_from_double(x), wl_fixed_from_double(y));
    flush();
}
void KWinBridge::mouse_button(unsigned int linux_button, bool down) {
    if (!impl_->fake) throw Error("input_unavailable", "The KWin fake-input interface is unavailable.");
    org_kde_kwin_fake_input_button(impl_->fake, linux_button, down ? 1 : 0);
    flush();
}
void KWinBridge::mouse_axis(unsigned int axis, double value) {
    if (!impl_->fake) throw Error("input_unavailable", "The KWin fake-input interface is unavailable.");
    org_kde_kwin_fake_input_axis(impl_->fake, axis, wl_fixed_from_double(value));
    flush();
}
void KWinBridge::key_keysym(unsigned long keysym, bool down) {
    if (!impl_->fake) throw Error("input_unavailable", "The KWin fake-input interface is unavailable.");
    org_kde_kwin_fake_input_keyboard_keysym(impl_->fake, static_cast<uint32_t>(keysym), down ? 1 : 0);
    flush();
}
void KWinBridge::flush() {
    if (!impl_->display) throw Error("input_unavailable", "The Wayland connection is unavailable.");
    if (wl_display_roundtrip(impl_->display) < 0)
        throw Error("input_failed", "The Wayland connection failed while sending input.");
}

} // namespace acecode::computer_use::linux_x11
#endif
