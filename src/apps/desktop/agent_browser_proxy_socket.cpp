#include "agent_browser_proxy_socket.hpp"

#ifdef __linux__

#include "ipc/agent_browser_runtime.hpp"
#include "ipc/unix_socket_peer.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <utility>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace acecode::desktop {
namespace {

using Clock = std::chrono::steady_clock;
constexpr int kPollIntervalMs = 50;

void set_nonblocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

bool transfer(int fd, void* buffer, std::size_t size, bool write,
              const std::atomic<bool>& stopping, std::chrono::seconds timeout) {
    constexpr std::size_t kMaxChunk = 1024u * 1024u;
    const auto deadline = Clock::now() + timeout;
    auto* bytes = static_cast<char*>(buffer);
    std::size_t offset = 0;
    while (offset < size && !stopping.load() && Clock::now() < deadline) {
        pollfd descriptor{fd, static_cast<short>(write ? POLLOUT : POLLIN), 0};
        const int polled = ::poll(&descriptor, 1, kPollIntervalMs);
        if (polled == 0 || (polled < 0 && errno == EINTR)) continue;
        if (polled < 0 || (descriptor.revents & descriptor.events) == 0) return false;
        const std::size_t chunk = std::min(size - offset, kMaxChunk);
        const ssize_t transferred = write ? ::send(fd, bytes + offset, chunk, MSG_NOSIGNAL)
                                          : ::recv(fd, bytes + offset, chunk, 0);
        if (transferred > 0) {
            offset += static_cast<std::size_t>(transferred);
        } else if (transferred == 0 ||
                   (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            return false;
        }
    }
    return offset == size;
}

} // namespace

AgentBrowserProxySocket::~AgentBrowserProxySocket() { stop(); }

std::string AgentBrowserProxySocket::start(const std::string& path, RequestHandler handler) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof(address.sun_path)) {
        return "Agent Browser Unix socket path is too long";
    }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    std::error_code error;
    std::filesystem::create_directories(path_from_utf8(path).parent_path(), error);
    if (error) return "failed to create Agent Browser runtime directory: " + error.message();

    listener_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listener_ < 0) {
        return std::string("failed to create Agent Browser Unix socket: ") + std::strerror(errno);
    }
    ::unlink(path.c_str());
    path_ = path;
    if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::chmod(path.c_str(), S_IRUSR | S_IWUSR) != 0 || ::listen(listener_, 8) != 0) {
        const std::string detail = std::strerror(errno);
        stop();
        return "failed to bind Agent Browser Unix socket: " + detail;
    }
    set_nonblocking(listener_);
    handler_ = std::move(handler);
    thread_ = JoiningThread(&AgentBrowserProxySocket::serve, this);
    return {};
}

void AgentBrowserProxySocket::stop() {
    stopping_.store(true);
    if (thread_.joinable()) thread_.join();
    if (listener_ >= 0) {
        ::close(listener_);
        listener_ = -1;
        ::unlink(path_.c_str());
    }
}

void AgentBrowserProxySocket::serve() {
    while (!stopping_.load()) {
        pollfd descriptor{listener_, POLLIN, 0};
        const int polled = ::poll(&descriptor, 1, kPollIntervalMs);
        if (polled == 0 || (polled < 0 && errno == EINTR)) continue;
        if (polled < 0 || (descriptor.revents & POLLIN) == 0) {
            LOG_ERROR(std::string("[agent-browser] proxy poll failed: ") + std::strerror(errno));
            return;
        }
        const int connection = ::accept4(listener_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (connection < 0) continue;
        if (unix_socket_peer_is_current_user(connection)) handle_connection(connection);
        ::close(connection);
    }
}

void AgentBrowserProxySocket::handle_connection(int connection) {
    using std::chrono::seconds;
    std::uint32_t request_size = 0;
    if (!transfer(connection, &request_size, sizeof(request_size), false, stopping_, seconds(5)) ||
        request_size == 0 || request_size > kAgentBrowserProxyMaxRequestBytes) {
        return;
    }
    std::string payload(request_size, '\0');
    if (!transfer(connection, payload.data(), payload.size(), false, stopping_, seconds(5))) return;
    std::string response =
        handler_(nlohmann::json::parse(payload, nullptr, false))
            .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (response.size() > kAgentBrowserProxyMaxResponseBytes) return;
    auto response_size = static_cast<std::uint32_t>(response.size());
    std::uint8_t acknowledgement = 0;
    if (transfer(connection, &response_size, sizeof(response_size), true, stopping_, seconds(10)) &&
        transfer(connection, response.data(), response.size(), true, stopping_, seconds(10))) {
        transfer(connection, &acknowledgement, sizeof(acknowledgement), false, stopping_,
                 seconds(2));
    }
}

} // namespace acecode::desktop

#endif
