#include "phone_lease.hpp"
#include <ace_host/database.hpp>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#endif

namespace acecode::daemon {
using ace::mobile::Database;

// Without a name the one of the whole computer.
PhoneLease::Lock PhoneLease::lock(const char* name) const {
    const auto path = name ? Database::file(home_,Database::Scope::LocalNetwork).replace_filename(name)
                           : std::filesystem::u8path(seat_) / "phone.lock";
#ifdef _WIN32
    Lock file(::CreateFileW(path.c_str(),GENERIC_READ | GENERIC_WRITE,FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    // Locked bytes cannot be read here. This one lies far behind the end, so
    // the data directory can still be copied to another place.
    OVERLAPPED position{};
    position.OffsetHigh = 1;
    if (file && !::LockFileEx(file.get(),LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&position)) file.reset();
    return file;
#else
    Lock fd(::open(path.c_str(),O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW,0600));
    if (fd && ::flock(fd.get(),LOCK_EX | LOCK_NB) != 0) fd.reset();
    return fd;
#endif
}

bool PhoneLease::take() {
    if (desktop_) {
        // A second window with a daemon of its own finds it taken, and waits in line.
        if (!claim_ && !refused_) claim_ = lock("desktop.lock");
    } else if (!lock("desktop.lock")) {
        release();
        return false;
    }
    if (!lease_) lease_ = lock("remote.lock");
    if (!lease_ || seat_.empty()) return static_cast<bool>(lease_);
    if (!only_) only_ = lock(nullptr);
    return static_cast<bool>(only_);
}

void PhoneLease::step_back() {
    refused_ = true;
    claim_.reset();
    release();
}
} // namespace acecode::daemon
