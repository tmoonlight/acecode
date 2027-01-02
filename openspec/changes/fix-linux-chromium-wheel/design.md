## Context

The fork includes `x11.hh` using relative paths from several other headers. An include directory containing just the replacement cannot reliably override those lookups.

## Decisions

Stage the small header tree in the build directory. Track input changes through CMake and update generated files only when their contents change. Keep the include path local to `linux_chromium_webview.cpp`. In-place edits would affect shared checkouts and fail on a read-only mount.

## Risks and removal

Match the complete grab block so that an unrelated loop cannot pass as a fix. Accept the exact previously patched block for existing builds. When the pinned fork provides the fix, remove staging and use its headers directly.
