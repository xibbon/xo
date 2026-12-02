#include "xo_server.hpp"

#include <algorithm>

#include "registry.hpp"

namespace xo {

namespace {
constexpr int kMaxAuthFailures = 2;
}

bool XoServer::start(const Config &config, std::string *error) {
    if (running_)
        return true;
    net::initialize();
    config_ = config;
    unix_listener_ = net::Socket::listen_unix(config.unix_path, error);
    if (!unix_listener_.valid())
        return false;
    unix_listener_.set_nonblocking(true);
    if (!config.tcp_host.empty()) {
        tcp_listener_ = net::Socket::listen_tcp(config.tcp_host, config.tcp_port, error, &bound_tcp_port_);
        if (!tcp_listener_.valid()) {
            unix_listener_.close();
            return false;
        }
        tcp_listener_.set_nonblocking(true);
    }
    if (!net::make_wake_pair(wake_read_, wake_write_)) {
        if (error)
            *error = "cannot create wake socket pair";
        return false;
    }
    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void XoServer::stop() {
    if (!running_.exchange(false))
        return;
    wake();
    if (thread_.joinable())
        thread_.join();
    connections_.clear();
    unix_listener_.close();
    tcp_listener_.close();
    wake_read_.close();
    wake_write_.close();
}

void XoServer::set_hello_result(json result) {
    std::lock_guard<std::mutex> lock(mutex_);
    hello_result_ = std::move(result);
}

bool XoServer::pop(IncomingRequest &out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (incoming_.empty())
        return false;
    out = std::move(incoming_.front());
    incoming_.pop_front();
    return true;
}

void XoServer::queue_locked(std::uint64_t connection, std::string frame) {
    outgoing_.emplace_back(connection, std::move(frame));
}

void XoServer::send(std::uint64_t connection, const json &message) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_locked(connection, encode_frame(message.dump()));
    }
    wake();
}

void XoServer::publish(const std::string &topic, const json &params) {
    const std::string frame = encode_frame(make_notification(topic, params).dump());
    bool any = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &entry : subscriptions_) {
            if (std::find(entry.second.begin(), entry.second.end(), topic) != entry.second.end()) {
                queue_locked(entry.first, frame);
                any = true;
            }
        }
    }
    if (any)
        wake();
}

void XoServer::subscribe(std::uint64_t connection, const std::string &topic, bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto &topics = subscriptions_[connection];
    topics.erase(std::remove(topics.begin(), topics.end(), topic), topics.end());
    if (enabled) {
        topics.push_back(topic);
        ++subscribe_count_;
    }
}

bool XoServer::has_subscribers(const std::string &topic) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : subscriptions_) {
        if (std::find(entry.second.begin(), entry.second.end(), topic) != entry.second.end())
            return true;
    }
    return false;
}

std::vector<std::string> XoServer::take_log() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.swap(log_);
    return out;
}

void XoServer::log(std::string line) {
    std::lock_guard<std::mutex> lock(mutex_);
    log_.push_back(std::move(line));
}

void XoServer::wake() {
    if (wake_write_.valid()) {
        const char b = 1;
        wake_write_.send_some(&b, 1);
    }
}

void XoServer::handle_frame(std::uint64_t id, Connection &c, const std::string &body) {
    json msg = json::parse(body, nullptr, false);
    if (msg.is_discarded() || !msg.is_object() || !msg.contains("method")) {
        c.outgoing += encode_frame(make_error(nullptr, err::ParseError, "invalid JSON-RPC message").dump());
        return;
    }
    // Check field types before reading them: nlohmann value() throws on a type
    // mismatch, and an exception on this thread stops the editor.
    json request_id = msg.contains("id") ? msg["id"] : json(nullptr);
    if (!request_id.is_null() && !request_id.is_string() && !request_id.is_number_integer())
        request_id = nullptr;
    if (!msg["method"].is_string()) {
        c.outgoing += encode_frame(make_error(request_id, err::InvalidRequest, "method must be a string").dump());
        return;
    }
    const std::string method = msg["method"].get<std::string>();
    json params = msg.contains("params") ? msg["params"] : json::object();
    if (params.is_null())
        params = json::object();
    if (!params.is_object()) {
        c.outgoing += encode_frame(make_error(request_id, err::InvalidParams, "params must be an object").dump());
        return;
    }
    auto string_param = [&params](const char *key) -> std::string {
        auto it = params.find(key);
        return it != params.end() && it->is_string() ? it->get<std::string>() : std::string();
    };

    if (method == "hello") {
        const std::string token = string_param("token");
        const std::string &expected = c.remote ? config_.tcp_token : config_.local_token;
        if (expected.empty() || !registry::token_equals(token, expected)) {
            ++c.auth_failures;
            c.outgoing += encode_frame(make_error(request_id, err::AuthFailed, "authentication failed").dump());
            log("xo: rejected a connection with a wrong token");
            if (c.auth_failures >= kMaxAuthFailures)
                c.closing = true;
            return;
        }
        c.authenticated = true;
        c.reader.set_max_size(kMaxFrameSize);
        json result;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            result = hello_result_;
        }
        c.outgoing += encode_frame(make_result(request_id, result).dump());
        return;
    }
    if (!c.authenticated) {
        c.outgoing += encode_frame(make_error(request_id, err::AuthFailed, "send hello with a token first").dump());
        c.closing = true;
        return;
    }
    if (method == "subscribe" || method == "unsubscribe") {
        const std::string topic = string_param("topic");
        const auto &topics = config_.topics;
        if (method == "subscribe" && std::find(topics.begin(), topics.end(), topic) == topics.end()) {
            std::string offered;
            for (const auto &t : topics)
                offered += (offered.empty() ? "" : ", ") + t;
            c.outgoing += encode_frame(make_error(request_id, err::InvalidParams,
                                                  "unknown topic '" + topic + "'; this editor offers: " +
                                                      (offered.empty() ? "none" : offered))
                                           .dump());
            return;
        }
        subscribe(id, topic, method == "subscribe");
        c.outgoing += encode_frame(make_result(request_id, {{"topic", topic}, {"subscribed", method == "subscribe"}}).dump());
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    incoming_.push_back(IncomingRequest{id, request_id, method, std::move(params), c.remote});
}

void XoServer::run() {
    std::vector<net::PollEntry> entries;
    std::vector<std::uint64_t> ids;
    char buffer[65536];

    while (running_) {
        // Move queued replies to their connections.
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto &item : outgoing_) {
                auto it = connections_.find(item.first);
                if (it != connections_.end())
                    it->second.outgoing += item.second;
            }
            outgoing_.clear();
        }

        entries.clear();
        ids.clear();
        entries.push_back({wake_read_.native(), true, false});
        ids.push_back(0);
        entries.push_back({unix_listener_.native(), true, false});
        ids.push_back(0);
        if (tcp_listener_.valid()) {
            entries.push_back({tcp_listener_.native(), true, false});
            ids.push_back(0);
        }
        const std::size_t first_connection = entries.size();
        for (auto &entry : connections_) {
            entries.push_back({entry.second.socket.native(), true, !entry.second.outgoing.empty()});
            ids.push_back(entry.first);
        }

        if (net::poll(entries, 1000) < 0)
            continue;
        if (!running_)
            break;

        if (entries[0].readable) {
            while (wake_read_.recv_some(buffer, sizeof(buffer)) > 0) {
            }
        }
        auto accept_from = [&](net::Socket &listener, bool remote) {
            while (true) {
                net::Socket s = listener.accept();
                if (!s.valid())
                    break;
                s.set_nonblocking(true);
                Connection c;
                c.socket = std::move(s);
                c.remote = remote;
                connections_.emplace(next_connection_++, std::move(c));
            }
        };
        if (entries[1].readable)
            accept_from(unix_listener_, false);
        if (tcp_listener_.valid() && entries[2].readable)
            accept_from(tcp_listener_, true);

        std::vector<std::uint64_t> dead;
        for (std::size_t i = first_connection; i < entries.size(); ++i) {
            const std::uint64_t id = ids[i];
            auto it = connections_.find(id);
            if (it == connections_.end())
                continue;
            Connection &c = it->second;
            bool close = entries[i].failed;

            if (!close && entries[i].readable) {
                while (true) {
                    long n = c.socket.recv_some(buffer, sizeof(buffer));
                    if (n == -2)
                        break;
                    if (n <= 0) {
                        close = true;
                        break;
                    }
                    c.reader.feed(buffer, static_cast<std::size_t>(n));
                }
                while (auto body = c.reader.next()) {
                    try {
                        handle_frame(id, c, *body);
                    } catch (const std::exception &e) {
                        log(std::string("xo: closing a connection after an error: ") + e.what());
                        close = true;
                        break;
                    }
                }
                if (c.reader.failed()) {
                    log("xo: closing a connection that sent an oversized frame");
                    close = true;
                }
            }
            if (!c.outgoing.empty()) {
                long n = c.socket.send_some(c.outgoing.data(), c.outgoing.size());
                if (n > 0)
                    c.outgoing.erase(0, static_cast<std::size_t>(n));
                else if (n == -1)
                    close = true;
            }
            if (c.closing && c.outgoing.empty())
                close = true;
            if (close)
                dead.push_back(id);
        }
        for (auto id : dead) {
            connections_.erase(id);
            std::lock_guard<std::mutex> lock(mutex_);
            subscriptions_.erase(id);
        }
    }
}

} // namespace xo
