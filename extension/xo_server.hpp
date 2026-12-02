// The RPC server that runs inside the editor. It does not use Godot APIs: the
// I/O thread accepts connections, reads frames and checks tokens, and the main
// thread takes requests with pop() and answers with reply().
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "framing.hpp"
#include "protocol.hpp"
#include "socket.hpp"

namespace xo {

struct IncomingRequest {
    std::uint64_t connection = 0;
    json id;
    std::string method;
    json params;
    bool remote = false; // arrived over TCP
};

class XoServer {
public:
    struct Config {
        std::string unix_path;
        std::string local_token;
        /// TCP stays off unless tcp_host is set.
        std::string tcp_host;
        int tcp_port = 0;
        std::string tcp_token;
        /// The notification topics that `subscribe` accepts.
        std::vector<std::string> topics;
    };

    ~XoServer() { stop(); }

    bool start(const Config &config, std::string *error);
    void stop();
    bool running() const { return running_.load(); }
    int tcp_port() const { return bound_tcp_port_; }

    /// The result that hello returns after a successful token check.
    void set_hello_result(json result);

    /// Main thread: takes the next request, if any.
    bool pop(IncomingRequest &out);

    /// Any thread: queues a complete JSON-RPC message for one connection.
    void send(std::uint64_t connection, const json &message);

    /// Any thread: sends a notification to every connection subscribed to topic.
    void publish(const std::string &topic, const json &params);
    void subscribe(std::uint64_t connection, const std::string &topic, bool enabled);
    /// Any thread: true when at least one connection is subscribed to topic.
    bool has_subscribers(const std::string &topic);
    /// Any thread: counts the `subscribe` requests. A publisher that sends
    /// the current state to a new subscriber compares it with its last value.
    std::uint64_t subscribe_count() const { return subscribe_count_.load(); }

    /// Main thread: log lines from the I/O thread, printed through Godot.
    std::vector<std::string> take_log();

private:
    struct Connection {
        net::Socket socket;
        FrameReader reader{64 * 1024}; // small limit until authenticated
        std::string outgoing;
        bool authenticated = false;
        bool remote = false;
        bool closing = false;
        int auth_failures = 0;
        std::vector<std::string> topics;
    };

    void run();
    void handle_frame(std::uint64_t id, Connection &c, const std::string &body);
    void queue_locked(std::uint64_t connection, std::string frame);
    void wake();
    void log(std::string line);

    Config config_;
    net::Socket unix_listener_;
    net::Socket tcp_listener_;
    net::Socket wake_read_;
    net::Socket wake_write_;
    int bound_tcp_port_ = 0;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> subscribe_count_{0};

    std::mutex mutex_;
    json hello_result_;
    std::deque<IncomingRequest> incoming_;
    std::vector<std::pair<std::uint64_t, std::string>> outgoing_;
    std::map<std::uint64_t, std::vector<std::string>> subscriptions_;
    std::vector<std::string> log_;

    // Owned by the I/O thread.
    std::map<std::uint64_t, Connection> connections_;
    std::uint64_t next_connection_ = 1;
};

} // namespace xo
