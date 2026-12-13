## Context

The reported session runs Plasma on Wayland with the green package at
`~/apps/acecode/`. `acecode-desktop` was shown with the window manager default
icon even though `~/.local/share/icons/hicolor/256x256/apps/acecode.png` exists.

Measured evidence:

- GTK 3.24 assigns `wmclass res_name=<prgname>`, `res_class=<Capitalized
  prgname>`; Wayland `xdg_toplevel.app_id` is `g_get_prgname()` at toplevel
  creation (`libgdk-3` `gdk_wayland_window_create_xdg_toplevel`).
- With the executable named `acecode-desktop`, the window is therefore
  `acecode-desktop`, while the installed entries are `acecode.desktop` (invite
  handler, regenerated on every launch) and `acecode-terminal.desktop`.
  Compositors match a window to `<app id or res_class>.desktop` or to an entry
  whose `StartupWMClass` equals it, so no entry matched.
- The regenerated `~/.local/share/applications/acecode.desktop` contains no
  `Icon` and no `StartupWMClass`.
- `assets/acecode.desktop` declares `Icon=acecode`, but the Linux package copies
  only the binary and `acecode-logo.png`; no icon-theme file is installed.
- Wayland has no client window-icon protocol. The existing
  `gtk_window_set_icon_from_file` fallback only affects X11 `_NET_WM_ICON`.

## Goals / Non-Goals

**Goals:**

- Make a newly started Desktop window resolve the ACECode icon in the taskbar
  or dock on both X11/XWayland and native Wayland, for the green package and
  distribution installs.
- Keep one application identity shared by the runtime window, the generated
  per-user entry and the shipped entry.

**Non-Goals:**

- Replace the Linux tray story, change Windows/macOS icon handling, or add an
  installer for Linux.
- Control third-party taskbars that ignore desktop-entry association entirely.

## Decisions

1. Set `g_get_prgname()` to `acecode` (the installed entry stem) before the
   first GTK window. This is the Wayland application id, and GTK derives the
   X11 `WM_CLASS` from the same name at `gtk_init`, so both surfaces report
   `acecode`/`Acecode`. The shared literal lives in
   `src/base/platform/linux_desktop_entry.hpp`.
2. Keep the icon lookup in the compositor: `apply_linux_window_identity`
   prefers the `acecode-logo.png` beside the executable, then the theme icon
   named by the same id, and leaves X11 `_NET_WM_ICON` populated through the
   first path. No new Wayland-specific protocol is used.
3. Build the per-user invite entry through a pure helper so `Icon` and
   `StartupWMClass` are covered by unit tests. The icon value is the
   `acecode-logo.png` copied beside the executable when present (green package)
   and the theme name `acecode` otherwise. Absolute paths are valid desktop
   entry `Icon` values and avoid requiring an icon-theme install for the green
   package.
4. Install `acecode-logo.png` as `share/icons/hicolor/256x256/apps/acecode.png`
   from the Desktop CMake rules so distribution installs resolve `Icon=acecode`.
5. Compare the generated entry with the stored file and skip the atomic rewrite
   when identical. Rewriting on every launch changes the mtime and makes desktop
   services rebuild their application database.

## Risks / Trade-offs

- Renaming the window class from `acecode-desktop` to `acecode` changes
  `WM_CLASS`. Window-manager rules written by hand against the old value stop
  matching, but no ACECode code or shipped file referenced it.
- An absolute `Icon` path becomes stale if the package is moved; the entry is
  regenerated on the next launch, and the theme name still works when the icon
  package is installed.
- The generated entry still shadows a system-wide `acecode.desktop` for the
  current user. It now carries the same identity and an icon, so the shadowing
  is no longer user-visible.

## Validation

Unit tests cover the generated entry's `Exec`, `Icon`, `StartupWMClass` and
escaping. Build `acecode-desktop` and inspect a launched window: on an isolated
X11 session it reported `WM_CLASS` `acecode`/`Acecode` and a 256x256
`_NET_WM_ICON`, and the regenerated entry pointed `Icon` at
`acecode-logo.png` with `StartupWMClass=acecode`. The reported Plasma Wayland
session confirms the dock icon after restart; the tarball layout keeps
`acecode-logo.png` beside the binary.
