#include "native_backend.hpp"
#include "linux_native.hpp"

#include <nlohmann/json.hpp>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
int g_signal_write_fd = -1;

void handle_termination(int) {
    acecode::computer_use::linux_x11::request_cancel();
    if (g_signal_write_fd >= 0) {
        const char byte = 1;
        const auto ignored = ::write(g_signal_write_fd, &byte, 1);
        (void)ignored;
    }
}

std::string lease_path() {
    const char* display = std::getenv("DISPLAY");
    std::string key = display && *display ? display : "default";
    for (char& ch : key)
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'))
            ch = '_';
    if (key.size() > 64) key.resize(64);
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    std::string directory = runtime && *runtime ? runtime : "";
    if (directory.empty()) {
        // Sessions without a runtime directory (su, cron, minimal containers).
        // /tmp is shared, so only a private directory we own may hold the lease.
        directory = "/tmp/acecode-" + std::to_string(static_cast<unsigned>(getuid()));
        struct stat status {};
        if ((::mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST) ||
            ::lstat(directory.c_str(), &status) != 0 || !S_ISDIR(status.st_mode) ||
            status.st_uid != getuid() || (status.st_mode & 0022) != 0) return {};
    }
    return directory + "/acecode-computer-use-x11-" + key + ".lock";
}

int acquire_lease(std::string& error_code, std::string& error_message) {
    const auto path = lease_path();
    const int lease = path.empty() ? -1
        : ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    struct stat status {};
    if (lease < 0 || ::fstat(lease, &status) != 0 || !S_ISREG(status.st_mode) ||
        status.st_uid != getuid() || status.st_nlink != 1) {
        // Not a competing owner: waiting for "its turn" would never help.
        error_code = "COMPUTER_USE_START_ERROR";
        error_message = "Could not create the desktop control lease. Check XDG_RUNTIME_DIR permissions.";
        if (lease >= 0) ::close(lease);
        return -1;
    }
    if (::flock(lease, LOCK_EX | LOCK_NB) != 0) {
        error_code = "COMPUTER_USE_BUSY";
        error_message = "Another ACECode instance owns this X11 display.";
        ::close(lease);
        return -1;
    }
    return lease;
}
} // namespace

int main(int argc, char** argv) {
    using json = nlohmann::json;
    if (argc == 2 && std::string(argv[1]) == "--availability") {
        try {
            const auto output = acecode::computer_use::linux_x11::probe_availability();
            std::cout << json{{"protocol_version", 1}, {"success", true}, {"output", output}}.dump(
                -1, ' ', false, json::error_handler_t::replace) << '\n' << std::flush;
            return 0;
        } catch (const std::exception& error) {
            std::cout << json{{"protocol_version", 1}, {"success", false},
                {"output", {{"error", "COMPUTER_USE_PROBE_ERROR"}, {"message", error.what()}}}}.dump(
                -1, ' ', false, json::error_handler_t::replace) << '\n' << std::flush;
            return 1;
        }
    }
    if (argc != 1) return 2;
    const pid_t parent = getppid();
    if (parent <= 1) return 2;
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || getppid() != parent) return 2;

    std::string lease_error, lease_message;
    const int lease = acquire_lease(lease_error, lease_message);
    if (lease < 0) {
        std::string ignored;
        std::getline(std::cin, ignored);
        std::cout << json{{"protocol_version", 1}, {"success", false},
            {"output", {{"error", lease_error}, {"message", lease_message}}}}.dump() << '\n' << std::flush;
        return 2;
    }

    int signal_pipe[2]{-1, -1};
    if (::pipe2(signal_pipe, O_CLOEXEC | O_NONBLOCK) != 0) { ::close(lease); return 2; }
    g_signal_write_fd = signal_pipe[1];
    struct sigaction action {};
    action.sa_handler = handle_termination;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
    signal(SIGPIPE, SIG_IGN);

    int exit_code = 0;
    try {
        acecode::computer_use::NativeBackend backend;
        constexpr std::size_t max_request = 256 * 1024;
        std::string line;
        bool input_open = true;
        bool done = false;
        while (!done) {
            struct pollfd fds[2]{};
            fds[0].fd = STDIN_FILENO;
            fds[0].events = POLLIN;
            fds[1].fd = signal_pipe[0];
            fds[1].events = POLLIN;
            const auto ready = ::poll(fds, 2, 25);
            if (ready < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (ready > 0 && (fds[1].revents & (POLLIN | POLLHUP))) {
                char drain[64];
                while (::read(signal_pipe[0], drain, sizeof(drain)) > 0) {}
                break;
            }
            if (input_open && ready > 0 && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
                char buffer[65536];
                const auto count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
                if (count > 0) {
                    for (ssize_t i = 0; i < count && !done; ++i) {
                        const char ch = buffer[i];
                        if (ch == '\n') {
                            if (line.empty()) continue;
                            auto request = json::parse(line, nullptr, false);
                            auto response = request.is_discarded()
                                ? json{{"success", false}, {"error", "invalid_json"},
                                       {"output", "Expected one JSON object per line."}}
                                : (!request.is_object() || !request.contains("protocol_version") ||
                                   request["protocol_version"] != 1)
                                    ? json{{"success", false}, {"error", "protocol_mismatch"},
                                           {"output", "Computer Use protocol version 1 is required."}}
                                    : backend.dispatch(request);
                            response["protocol_version"] = 1;
                            std::cout << response.dump(-1, ' ', false, json::error_handler_t::replace)
                                      << '\n' << std::flush;
                            line.clear();
                        } else {
                            if (line.size() >= max_request) {
                                std::cout << "{\"protocol_version\":1,\"success\":false,\"error\":\"request_too_large\",\"output\":\"Computer Use request exceeds 256 KiB.\"}\n"
                                          << std::flush;
                                exit_code = 3;
                                done = true;
                                break;
                            }
                            line.push_back(ch);
                        }
                    }
                } else if (count == 0) {
                    input_open = false;
                    done = true;
                } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    done = true;
                }
            }
            if (!done) backend.tick();
        }
    } catch (const std::exception& error) {
        std::cout << json{{"protocol_version", 1}, {"success", false},
            {"error", "native_initialization_failed"}, {"output", error.what()}}.dump() << '\n' << std::flush;
        exit_code = 1;
    }
    g_signal_write_fd = -1;
    ::close(signal_pipe[0]);
    ::close(signal_pipe[1]);
    ::close(lease);
    return exit_code;
}
