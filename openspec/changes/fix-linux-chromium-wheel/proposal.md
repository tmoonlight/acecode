## Why

The Linux Chromium container intercepts wheel events before they reach the browser. PR #269 narrows the grab, but its configure step edits the dependency checkout, including a caller-supplied source tree.

## What Changes

- Keep passive grabs for buttons 1–3 and let Chromium receive vertical and horizontal wheel input directly.
- Prepare the fixed headers inside the build directory and reject unrecognized input.

## Capabilities

### New Capabilities

- `linux-chromium-wheel` covers click and wheel delivery and isolation of the build-time patch.

### Modified Capabilities

None.

## Impact

Only the Linux desktop Chromium translation unit uses the patched headers. The web UI, WebKitGTK and other platforms keep their existing input paths.
