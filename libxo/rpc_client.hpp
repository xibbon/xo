// Synchronous JSON-RPC client for one editor instance.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "framing.hpp"
#include "protocol.hpp"
#include "socket.hpp"

namespace xo {

struct Endpoint {
    enum class Kind { Unix, Tcp } kind = Kind::Unix;
    std::string path; // Unix
    std::string host; // Tcp
    int port = 0;     // Tcp
};

/// Parses "unix:<path>", "tcp:<host>:<port>" or a bare "<host>:<port>".
bool parse_endpoint(const std::string &text, Endpoint &out, std::string *error);

class RpcClient {
public:
    /// Connects and sends hello. Throws RpcError on failure.
    void connect(const std::string &endpoint, const std::string &token, int timeout_ms,
                 const std::atomic<bool> *cancel = nullptr);

    /// Closes the underlying socket.
    void close();

    /// True while the client has an open socket.
    bool connected() const { return socket_.valid(); }

    /// Non-blocking check for whether the peer already closed the cached socket.
    bool peer_closed() const { return socket_.peer_closed(); }

    /// Sends one request and waits for its reply. Notifications that arrive
    /// first go to on_notification. Throws RpcError for an error reply, a
    /// timeout, cancellation or a transport failure.
    json call(const std::string &method, json params = nullptr, int timeout_ms = 30000,
              const std::atomic<bool> *cancel = nullptr);

    /// Waits for one notification. Returns false on timeout.
    bool read_notification(json &out, int timeout_ms);

    /// The result of the hello request: instance info and capabilities.
    const json &hello() const { return hello_; }

    std::function<void(const json &)> on_notification;

private:
    json read_message(int timeout_ms, const std::atomic<bool> *cancel = nullptr);

    net::Socket socket_;
    FrameReader reader_;
    std::int64_t next_id_ = 1;
    json hello_;
};

} // namespace xo
