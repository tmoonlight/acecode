#pragma once

#include <memory>

namespace acecode::computer_use::linux_x11 {

// Temporarily disables an active fcitx5 input method while synthetic text is
// typed, then restores its previous active state on destruction.
class ImeGuard {
public:
    ImeGuard();
    ~ImeGuard();
    ImeGuard(const ImeGuard&) = delete;
    ImeGuard& operator=(const ImeGuard&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace acecode::computer_use::linux_x11
