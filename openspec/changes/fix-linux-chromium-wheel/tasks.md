## 1. Linux Chromium

- [x] 1.1 Stage the patched headers for the Chromium source and document their lifetime. Verify a clean diff in the pinned dependency after configuration.
- [x] 1.2 Add and run a regression test for repeated builds, read-only inputs, prepatched input and drift.
- [x] 1.3 Compile the Linux Chromium source and compare button delivery before and after the patch on a virtual X server.

## Verification

With the pinned fork at `15e00d21`, GCC compiled `linux_chromium_webview.cpp` on Debian arm64 using the staged headers. Under Xvfb, XTest sent buttons 1–7 to a child of the fork's container. The original intercepted all seven. The patched container intercepted 1–3 only, and the child received each press and release once.
