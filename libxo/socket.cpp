#include "socket.hpp"

#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>
// Protocol fields are named near and far.
#undef near
#undef far
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace xo::net {

namespace {

#ifdef _WIN32
bool would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
#else
bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK; }
#endif

bool fill_unix_address(const std::string &path, sockaddr_un &addr, std::string *error) {
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        if (error)
            *error = "socket path is too long (" + std::to_string(path.size()) + " bytes): " + path;
        return false;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return true;
}

void set_error(std::string *error, const std::string &what) {
    if (error)
        *error = what + ": " + last_error_string();
}

} // namespace

bool initialize() {
#ifdef _WIN32
    static bool done = false;
    if (!done) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
            return false;
        done = true;
    }
    return true;
#else
    std::signal(SIGPIPE, SIG_IGN);
    return true;
#endif
}

std::string last_error_string() {
#ifdef _WIN32
    int code = WSAGetLastError();
    char buffer[256] = {0};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buffer,
                   sizeof(buffer), nullptr);
    std::string text = buffer;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    return text + " (" + std::to_string(code) + ")";
#else
    return std::strerror(errno);
#endif
}

native_socket Socket::invalid_value() {
#ifdef _WIN32
    return static_cast<native_socket>(INVALID_SOCKET);
#else
    return -1;
#endif
}

bool Socket::valid() const { return fd_ != invalid_value(); }

bool Socket::peer_closed() const {
    if (!valid())
        return true;
    std::vector<PollEntry> entries = {{fd_, true, false, false, false, false}};
    const int rc = poll(entries, 0);
    if (rc < 0)
        return true;
    if (rc == 0)
        return false;
    if (entries[0].failed)
        return true;
    if (entries[0].readable) {
        char ch = 0;
#ifdef _WIN32
        const int n = ::recv(static_cast<SOCKET>(fd_), &ch, 1, MSG_PEEK);
        if (n == 0)
            return true;
        if (n < 0 && !would_block())
            return true;
#else
        const ssize_t n = ::recv(fd_, &ch, 1, MSG_PEEK);
        if (n == 0)
            return true;
        if (n < 0 && !would_block())
            return true;
#endif
    }
    return false;
}

void Socket::close() {
    if (!valid())
        return;
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(fd_));
#else
    ::close(fd_);
#endif
    fd_ = invalid_value();
}

bool Socket::set_nonblocking(bool enabled) {
#ifdef _WIN32
    u_long mode = enabled ? 1 : 0;
    return ioctlsocket(static_cast<SOCKET>(fd_), FIONBIO, &mode) == 0;
#else
    int flags = fcntl(fd_, F_GETFL, 0);
    if (flags < 0)
        return false;
    flags = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return fcntl(fd_, F_SETFL, flags) == 0;
#endif
}

long Socket::recv_some(void *data, std::size_t size) {
#ifdef _WIN32
    int n = ::recv(static_cast<SOCKET>(fd_), static_cast<char *>(data), static_cast<int>(size), 0);
#else
    ssize_t n;
    do {
        n = ::recv(fd_, data, size, 0);
    } while (n < 0 && errno == EINTR);
#endif
    if (n < 0)
        return would_block() ? -2 : -1;
    return static_cast<long>(n);
}

long Socket::send_some(const void *data, std::size_t size) {
#ifdef _WIN32
    int n = ::send(static_cast<SOCKET>(fd_), static_cast<const char *>(data), static_cast<int>(size), 0);
#else
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    ssize_t n;
    do {
        n = ::send(fd_, data, size, flags);
    } while (n < 0 && errno == EINTR);
#endif
    if (n < 0)
        return would_block() ? -2 : -1;
    return static_cast<long>(n);
}

bool Socket::send_all(const void *data, std::size_t size, int timeout_ms) {
    const char *p = static_cast<const char *>(data);
    while (size > 0) {
        long n = send_some(p, size);
        if (n == -2) {
            std::vector<PollEntry> e{{fd_, false, true}};
            if (poll(e, timeout_ms) <= 0 || e[0].failed)
                return false;
            continue;
        }
        if (n <= 0)
            return false;
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

Socket Socket::accept() {
#ifdef _WIN32
    SOCKET s = ::accept(static_cast<SOCKET>(fd_), nullptr, nullptr);
    return Socket(static_cast<native_socket>(s));
#else
    int s;
    do {
        s = ::accept(fd_, nullptr, nullptr);
    } while (s < 0 && errno == EINTR);
    if (s >= 0)
        fcntl(s, F_SETFD, FD_CLOEXEC);
    return Socket(s);
#endif
}

Socket Socket::connect_unix(const std::string &path, std::string *error) {
    sockaddr_un addr;
    if (!fill_unix_address(path, addr, error))
        return Socket();
    Socket s(static_cast<native_socket>(::socket(AF_UNIX, SOCK_STREAM, 0)));
    if (!s.valid()) {
        set_error(error, "socket(AF_UNIX)");
        return Socket();
    }
    if (::connect(s.native(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        set_error(error, "connect " + path);
        return Socket();
    }
    return s;
}

Socket Socket::connect_tcp(const std::string &host, int port, std::string *error) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *result = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &result) != 0 || !result) {
        if (error)
            *error = "cannot resolve host " + host;
        return Socket();
    }
    Socket s;
    for (addrinfo *ai = result; ai; ai = ai->ai_next) {
        Socket candidate(static_cast<native_socket>(::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol)));
        if (!candidate.valid())
            continue;
        if (::connect(candidate.native(), ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
            s = std::move(candidate);
            break;
        }
    }
    freeaddrinfo(result);
    if (!s.valid()) {
        set_error(error, "connect " + host + ":" + service);
        return Socket();
    }
    int one = 1;
    setsockopt(s.native(), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&one), sizeof(one));
    return s;
}

Socket Socket::listen_unix(const std::string &path, std::string *error) {
    sockaddr_un addr;
    if (!fill_unix_address(path, addr, error))
        return Socket();
#ifdef _WIN32
    DeleteFileA(path.c_str());
#else
    ::unlink(path.c_str());
#endif
    Socket s(static_cast<native_socket>(::socket(AF_UNIX, SOCK_STREAM, 0)));
    if (!s.valid()) {
        set_error(error, "socket(AF_UNIX)");
        return Socket();
    }
#ifndef _WIN32
    fcntl(s.native(), F_SETFD, FD_CLOEXEC);
    // The socket file is created with 0600 so only this user can connect.
    mode_t old_mask = umask(0077);
#endif
    int rc = ::bind(s.native(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
#ifndef _WIN32
    umask(old_mask);
#endif
    if (rc != 0) {
        set_error(error, "bind " + path);
        return Socket();
    }
    if (::listen(s.native(), 16) != 0) {
        set_error(error, "listen " + path);
        return Socket();
    }
    return s;
}

Socket Socket::listen_tcp(const std::string &host, int port, std::string *error, int *bound_port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo *result = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(host.empty() ? nullptr : host.c_str(), service.c_str(), &hints, &result) != 0 || !result) {
        if (error)
            *error = "cannot resolve listen address " + host;
        return Socket();
    }
    Socket s(static_cast<native_socket>(::socket(result->ai_family, result->ai_socktype, result->ai_protocol)));
    if (!s.valid()) {
        freeaddrinfo(result);
        set_error(error, "socket(tcp)");
        return Socket();
    }
    int one = 1;
    setsockopt(s.native(), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&one), sizeof(one));
    int rc = ::bind(s.native(), result->ai_addr, static_cast<int>(result->ai_addrlen));
    freeaddrinfo(result);
    if (rc != 0) {
        set_error(error, "bind " + host + ":" + service);
        return Socket();
    }
    if (::listen(s.native(), 16) != 0) {
        set_error(error, "listen");
        return Socket();
    }
    if (bound_port) {
        sockaddr_storage ss{};
        socklen_t len = sizeof(ss);
        if (getsockname(s.native(), reinterpret_cast<sockaddr *>(&ss), &len) == 0) {
            if (ss.ss_family == AF_INET)
                *bound_port = ntohs(reinterpret_cast<sockaddr_in *>(&ss)->sin_port);
            else if (ss.ss_family == AF_INET6)
                *bound_port = ntohs(reinterpret_cast<sockaddr_in6 *>(&ss)->sin6_port);
        }
    }
    return s;
}

int poll(std::vector<PollEntry> &entries, int timeout_ms) {
#ifdef _WIN32
    std::vector<WSAPOLLFD> fds(entries.size());
#else
    std::vector<pollfd> fds(entries.size());
#endif
    for (std::size_t i = 0; i < entries.size(); ++i) {
#ifdef _WIN32
        fds[i].fd = static_cast<SOCKET>(entries[i].fd);
#else
        fds[i].fd = entries[i].fd;
#endif
        fds[i].events = static_cast<short>((entries[i].want_read ? POLLIN : 0) | (entries[i].want_write ? POLLOUT : 0));
        fds[i].revents = 0;
    }
#ifdef _WIN32
    int rc = WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), timeout_ms);
#else
    int rc;
    do {
        rc = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), timeout_ms);
    } while (rc < 0 && errno == EINTR);
#endif
    if (rc < 0)
        return -1;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const short r = fds[i].revents;
        entries[i].readable = (r & (POLLIN | POLLHUP)) != 0;
        entries[i].writable = (r & POLLOUT) != 0;
        entries[i].failed = (r & (POLLERR | POLLNVAL)) != 0;
    }
    return rc;
}

bool make_wake_pair(Socket &read_end, Socket &write_end) {
#ifdef _WIN32
    // No socketpair on Windows: connect two loopback TCP sockets.
    std::string error;
    int port = 0;
    Socket listener = Socket::listen_tcp("127.0.0.1", 0, &error, &port);
    if (!listener.valid())
        return false;
    write_end = Socket::connect_tcp("127.0.0.1", port, &error);
    if (!write_end.valid())
        return false;
    read_end = listener.accept();
    if (!read_end.valid())
        return false;
#else
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return false;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    read_end = Socket(fds[0]);
    write_end = Socket(fds[1]);
#endif
    read_end.set_nonblocking(true);
    write_end.set_nonblocking(true);
    return true;
}

bool wait_readable(const Socket &s, int timeout_ms) {
    std::vector<PollEntry> e{{s.native(), true, false}};
    return poll(e, timeout_ms) > 0 && (e[0].readable || e[0].failed);
}

} // namespace xo::net
