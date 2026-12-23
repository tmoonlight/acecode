#pragma once

#ifdef __linux__
#include "linux_native.hpp"

#include <memory>

namespace acecode::computer_use::linux_x11 {

// Native KDE/KWin Wayland backend. Uses D-Bus ScreenShot2 for per-window
// screenshots and the org_kde_kwin_fake_input Wayland protocol for input.
class KWinBackend {
public:
    explicit KWinBackend(X11State& accessibility_state);
    ~KWinBackend();
    KWinBackend(const KWinBackend&) = delete;
    KWinBackend& operator=(const KWinBackend&) = delete;

    bool available() const;
    json dispatch(const json& request);
    void tick();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

json kwin_probe_availability();

} // namespace acecode::computer_use::linux_x11
#endif
