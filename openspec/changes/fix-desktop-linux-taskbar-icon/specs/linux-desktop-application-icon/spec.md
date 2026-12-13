## Purpose

Keeps the Linux Desktop window associated with the installed ACECode desktop
entry so taskbars and docks display the ACECode icon instead of the window
manager default.

## ADDED Requirements

### Requirement: Linux window identity matches the desktop entry
ACECode Desktop SHALL name its process and main window with the file stem of
the installed `acecode.desktop` entry before the window becomes visible, so
Wayland application ids and X11 `WM_CLASS` resolve to that entry.

#### Scenario: Wayland taskbar lookup
- **WHEN** ACECode Desktop opens a window on a Wayland session
- **THEN** the window's application id is `acecode` and the compositor can resolve `acecode.desktop`

#### Scenario: X11 window class
- **WHEN** ACECode Desktop opens a window through X11 or XWayland
- **THEN** the window's class matches `acecode` and still carries the file icon as a fallback

### Requirement: Desktop entries carry a resolvable icon
The per-user invite entry ACECode writes and the packaged
`share/applications/acecode.desktop` SHALL provide `Icon` and `StartupWMClass`
values that match the window identity, and packaged Linux installs SHALL place
the artwork where the icon theme lookup finds it.

#### Scenario: Green package without icon-theme install
- **WHEN** the application runs from an extracted package that keeps `acecode-logo.png` beside the executable
- **THEN** the regenerated per-user entry points `Icon` at that artwork and keeps `StartupWMClass=acecode`

#### Scenario: Distribution install
- **WHEN** a Linux package installs the desktop entry and the hicolor artwork
- **THEN** `Icon=acecode` resolves through the icon theme and the entry declares the same startup window class

#### Scenario: Unchanged entry
- **WHEN** the startup registration computes an entry identical to the stored one
- **THEN** ACECode does not rewrite the file
