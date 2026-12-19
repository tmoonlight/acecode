#pragma once
// Minimal client bindings for the KDE Plasma window management protocol.
// The protocol definitions in ../.../kwin_plasma_window_protocol.c are
// generated from plasma-wayland-protocols (LGPL-2.1-or-later).

#include <wayland-client.h>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

struct org_kde_plasma_window_management;
struct org_kde_plasma_window;

extern const struct wl_interface org_kde_plasma_window_management_interface;
extern const struct wl_interface org_kde_plasma_window_interface;

enum org_kde_plasma_window_state {
    ORG_KDE_PLASMA_WINDOW_STATE_ACTIVE = 0x1,
    ORG_KDE_PLASMA_WINDOW_STATE_MINIMIZED = 0x2,
    ORG_KDE_PLASMA_WINDOW_STATE_MAXIMIZED = 0x4,
    ORG_KDE_PLASMA_WINDOW_STATE_FULLSCREEN = 0x8,
    ORG_KDE_PLASMA_WINDOW_STATE_SKIPTASKBAR = 0x1000,
    ORG_KDE_PLASMA_WINDOW_STATE_SKIPSWITCHER = 0x40000,
    ORG_KDE_PLASMA_WINDOW_STATE_EXCLUDE_FROM_CAPTURE = 0x200000,
};

struct org_kde_plasma_window_management_listener {
    void (*show_desktop_changed)(void*, struct org_kde_plasma_window_management*, uint32_t);
    void (*window)(void*, struct org_kde_plasma_window_management*, uint32_t);
    void (*stacking_order_changed)(void*, struct org_kde_plasma_window_management*, struct wl_array*);
    void (*stacking_order_uuid_changed)(void*, struct org_kde_plasma_window_management*, const char*);
    void (*window_with_uuid)(void*, struct org_kde_plasma_window_management*, uint32_t, const char*);
    void (*stacking_order_changed_2)(void*, struct org_kde_plasma_window_management*);
};

struct org_kde_plasma_window_listener {
    void (*title_changed)(void*, struct org_kde_plasma_window*, const char*);
    void (*app_id_changed)(void*, struct org_kde_plasma_window*, const char*);
    void (*state_changed)(void*, struct org_kde_plasma_window*, uint32_t);
    void (*virtual_desktop_changed)(void*, struct org_kde_plasma_window*, int32_t);
    void (*themed_icon_name_changed)(void*, struct org_kde_plasma_window*, const char*);
    void (*unmapped)(void*, struct org_kde_plasma_window*);
    void (*initial_state)(void*, struct org_kde_plasma_window*);
    void (*parent_window)(void*, struct org_kde_plasma_window*, struct org_kde_plasma_window*);
    void (*geometry)(void*, struct org_kde_plasma_window*, int32_t, int32_t, uint32_t, uint32_t);
    void (*icon_changed)(void*, struct org_kde_plasma_window*);
    void (*pid_changed)(void*, struct org_kde_plasma_window*, uint32_t);
    void (*virtual_desktop_entered)(void*, struct org_kde_plasma_window*, const char*);
    void (*virtual_desktop_left)(void*, struct org_kde_plasma_window*, const char*);
    void (*application_menu)(void*, struct org_kde_plasma_window*, const char*, const char*);
    void (*activity_entered)(void*, struct org_kde_plasma_window*, const char*);
    void (*activity_left)(void*, struct org_kde_plasma_window*, const char*);
    void (*resource_name_changed)(void*, struct org_kde_plasma_window*, const char*);
    void (*client_geometry)(void*, struct org_kde_plasma_window*, int32_t, int32_t, uint32_t, uint32_t);
};

static inline int org_kde_plasma_window_management_add_listener(
    struct org_kde_plasma_window_management* manager,
    const struct org_kde_plasma_window_management_listener* listener, void* data) {
    return wl_proxy_add_listener(reinterpret_cast<struct wl_proxy*>(manager),
        reinterpret_cast<void (**)(void)>(const_cast<struct org_kde_plasma_window_management_listener*>(listener)), data);
}

static inline struct org_kde_plasma_window* org_kde_plasma_window_management_get_window_by_uuid(
    struct org_kde_plasma_window_management* manager, const char* uuid) {
    return reinterpret_cast<struct org_kde_plasma_window*>(wl_proxy_marshal_flags(
        reinterpret_cast<struct wl_proxy*>(manager), 2, &org_kde_plasma_window_interface,
        wl_proxy_get_version(reinterpret_cast<struct wl_proxy*>(manager)), 0, nullptr, uuid));
}

static inline int org_kde_plasma_window_add_listener(struct org_kde_plasma_window* window,
    const struct org_kde_plasma_window_listener* listener, void* data) {
    return wl_proxy_add_listener(reinterpret_cast<struct wl_proxy*>(window),
        reinterpret_cast<void (**)(void)>(const_cast<struct org_kde_plasma_window_listener*>(listener)), data);
}

static inline void org_kde_plasma_window_set_state(struct org_kde_plasma_window* window,
    uint32_t flags, uint32_t state) {
    wl_proxy_marshal_flags(reinterpret_cast<struct wl_proxy*>(window), 0, nullptr,
        wl_proxy_get_version(reinterpret_cast<struct wl_proxy*>(window)), 0, flags, state);
}

static inline void org_kde_plasma_window_destroy(struct org_kde_plasma_window* window) {
    if (!window) return;
    wl_proxy_marshal_flags(reinterpret_cast<struct wl_proxy*>(window), 7, nullptr,
        wl_proxy_get_version(reinterpret_cast<struct wl_proxy*>(window)), WL_MARSHAL_FLAG_DESTROY);
}

static inline void org_kde_plasma_window_management_destroy(struct org_kde_plasma_window_management* manager) {
    if (manager) wl_proxy_destroy(reinterpret_cast<struct wl_proxy*>(manager));
}

#ifdef __cplusplus
}
#endif
