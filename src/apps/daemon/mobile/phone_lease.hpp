#pragma once
#include "platform/process/unique_resources.hpp"
#include <string>

namespace acecode::daemon {
// Several daemons may share a data directory. The relay knows a computer once,
// so one of them speaks for it until it goes away. The daemon of the desktop
// goes first: a session belongs to the daemon that runs it, and the phone should
// find the ones that are open in the window. And one computer is one entry on the
// phone, so whatever data directories there are, only one of them answers.
class PhoneLease {
public:
    // home: the data directory, in which mobile/ exists. seat: the folder all
    // data directories of this computer share, see machine_folder().
    PhoneLease(std::string home, bool desktop, std::string seat = {})
        : home_(std::move(home)), seat_(std::move(seat)), desktop_(desktop) {}
    // Whether this daemon answers phones now. Ask again every now and then: one
    // without a window makes way as soon as the desktop is there.
    bool take();
    // Not, because an ACECode with another data directory does.
    bool elsewhere() const { return lease_ && !only_ && !seat_.empty(); }
    void release() {
        only_.reset();
        lease_.reset();
    }
    // The relay refused this daemon, another one may be welcome. accepted() ends it.
    void step_back();
    void accepted() { refused_ = false; }
private:
#ifdef _WIN32
    using Lock = platform::UniqueHandle;
#else
    using Lock = platform::UniqueFd;
#endif
    Lock lock(const char* name) const;

    const std::string home_, seat_;
    const bool desktop_;
    bool refused_ = false;
    Lock claim_, lease_, only_;
};
} // namespace acecode::daemon
