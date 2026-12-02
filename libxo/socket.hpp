// Minimal socket layer: AF_UNIX and TCP stream sockets over POSIX or Winsock.
// Windows 10 1803+ supplies AF_UNIX, so one code path serves all platforms.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace xo::net {

#ifdef _WIN32
using native_socket = std::uintptr_t;
#else
using native_socket = int;
#endif

/// Call once per process before other calls. It starts Winsock on Windows
/// and ignores SIGPIPE on POSIX.
bool initialize();

class Socket {
public:
    Socket() = default;
    explicit Socket(native_socket fd) : fd_(fd) {}
    ~Socket() { close(); }
    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;
    Socket(Socket &&other) noexcept : fd_(other.release()) {}
    Socket &operator=(Socket &&other) noexcept {
        if (this != &other) {
            close();
            fd_ = other.release();
        }
        return *this;
    }

    bool valid() const;
    /// Non-blocking probe: true if the socket is invalid or the peer has closed/errored.
    bool peer_closed() const;
    native_socket native() const { return fd_; }
    native_socket release() {
        native_socket f = fd_;
        fd_ = invalid_value();
        return f;
    }
    void close();

    bool set_nonblocking(bool enabled);

    /// Writes all bytes. Blocks, but gives up after timeout_ms without progress
    /// (a negative value waits forever).
    bool send_all(const void *data, std::size_t size, int timeout_ms = -1);
    /// Returns bytes read, 0 on orderly close, -1 on error, -2 when it would block.
    long recv_some(void *data, std::size_t size);
    /// Returns bytes written, -1 on error, -2 when it would block.
    long send_some(const void *data, std::size_t size);

    Socket accept();

    static Socket connect_unix(const std::string &path, std::string *error);
    static Socket connect_tcp(const std::string &host, int port, std::string *error);
    /// Removes a stale socket file at path, then binds and listens.
    static Socket listen_unix(const std::string &path, std::string *error);
    /// Binds and listens. When port is 0, *bound_port receives the chosen port.
    static Socket listen_tcp(const std::string &host, int port, std::string *error, int *bound_port = nullptr);

    static native_socket invalid_value();

private:
    native_socket fd_ = invalid_value();
};

struct PollEntry {
    native_socket fd;
    bool want_read = false;
    bool want_write = false;
    bool readable = false;
    bool writable = false;
    bool failed = false;
};

/// Returns the number of ready entries, 0 on timeout, -1 on error.
int poll(std::vector<PollEntry> &entries, int timeout_ms);

/// A connected pair used to wake a poll loop from another thread.
bool make_wake_pair(Socket &read_end, Socket &write_end);

/// Waits until the socket is readable. Returns false on timeout or error.
bool wait_readable(const Socket &s, int timeout_ms);

std::string last_error_string();

} // namespace xo::net
