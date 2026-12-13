## 1. Window identity

- [x] 1.1 Set the Desktop program name to the installed desktop entry stem before GTK initializes; keep the shared literal in `src/base/platform/linux_desktop_entry.hpp`.
- [x] 1.2 Apply the packaged artwork to the main window, falling back to the theme icon named by the same id, and log only when neither is available.

## 2. Desktop entry and packaging

- [x] 2.1 Build the per-user invite entry through a tested pure helper that carries `Icon` and `StartupWMClass`, using the sibling artwork when present and the theme name otherwise.
- [x] 2.2 Skip rewriting an identical entry so desktop services do not rescan on every launch.
- [x] 2.3 Add `StartupWMClass`/`StartupNotify` to `assets/acecode.desktop` and install the artwork into the hicolor icon theme from CMake.

## 3. Validation

- [x] 3.1 Add focused unit tests for the generated entry (identity, icon fallback, escaping, unsafe executable); build `acecode_unit_tests` and pass `--gtest_filter='InviteProtocol.*:InviteClipboard.*'`.
- [x] 3.2 Build `acecode-desktop`; an isolated X11 launch reported `WM_CLASS` `acecode`/`Acecode` and a 256x256 `_NET_WM_ICON`, a native Wayland launch sent `xdg_toplevel.set_app_id("acecode")`, and the regenerated entry kept its icon path and stayed byte-identical on relaunch.
- [x] 3.3 Run `git diff --check`, layer/file-size/ownership checks, and review the final diff for unrelated changes.
