## Why

On Linux the Desktop window is listed in the taskbar/dock with the window
manager's generic icon. GTK derives the Wayland application id (and the X11
`WM_CLASS`) from the executable name `acecode-desktop`, while the installed
entry is `acecode.desktop`, so compositors cannot associate the window with the
application. The invite-handler entry ACECode writes into
`~/.local/share/applications/acecode.desktop` on every launch also has no
`Icon` or `StartupWMClass`, and the packaged tarball installs no icon-theme
artwork at all. `gtk_window_set_icon_from_file` only reaches X11
`_NET_WM_ICON`, so it cannot fix the Wayland session that reported the problem.

## What Changes

- Name the Desktop process and its main window after the installed entry
  (`acecode`) before any GTK window exists, and keep the X11 window class equal
  to it.
- Keep `Icon` and `StartupWMClass` in the per-user invite-handler entry, using
  the artwork beside the executable when it exists and the theme name otherwise.
- Add `StartupWMClass`/`StartupNotify` to the shipped desktop entry and install
  the artwork into the hicolor icon theme so distribution installs resolve
  `Icon=acecode`.
- Avoid rewriting an unchanged desktop entry, which otherwise makes desktop
  services rescan the application database on every launch.

## Capabilities

### New Capabilities

- `linux-desktop-application-icon`: Linux Desktop windows carry the same
  application identity as the installed desktop entry, so taskbars and docks
  show the ACECode icon instead of the window manager default.

### Modified Capabilities

None.

## Impact

Linux-only Desktop startup, main-window setup, the per-user invite desktop
entry, the shipped `assets/acecode.desktop`, and the Desktop CMake install
rules. No daemon protocol, settings, Windows or macOS behavior changes.
