#pragma once

#include <sys/socket.h>
#include <unistd.h>

namespace acecode {

// Unix 套接字的另一端是不是当前用户的进程(macOS / Linux)。
inline bool unix_socket_peer_is_current_user(int socket_fd) {
#ifdef __APPLE__
    uid_t uid = static_cast<uid_t>(-1);
    gid_t gid = static_cast<gid_t>(-1);
    return ::getpeereid(socket_fd, &uid, &gid) == 0 && uid == ::geteuid();
#else
    ucred peer{};
    socklen_t size = sizeof(peer);
    return ::getsockopt(socket_fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 &&
           peer.uid == ::geteuid();
#endif
}

} // namespace acecode
