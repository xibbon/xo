#include "rpc_client.hpp"

#include <algorithm>
#include <chrono>

namespace xo {

bool parse_endpoint(const std::string &text, Endpoint &out, std::string *error) {
    auto parse_host_port = [&](const std::string &hp) -> bool {
        const auto colon = hp.rfind(':');
        if (colon == std::string::npos || colon == 0) {
            if (error)
                *error = "expected host:port, got '" + hp + "'";
            return false;
        }
        out.kind = Endpoint::Kind::Tcp;
        out.host = hp.substr(0, colon);
        if (out.host.size() > 2 && out.host.front() == '[' && out.host.back() == ']')
            out.host = out.host.substr(1, out.host.size() - 2);
        try {
            out.port = std::stoi(hp.substr(colon + 1));
        } catch (...) {
            if (error)
                *error = "invalid port in '" + hp + "'";
            return false;
        }
        return true;
    };
    if (text.rfind("unix:", 0) == 0) {
        out.kind = Endpoint::Kind::Unix;
        out.path = text.substr(5);
        return true;
    }
    if (text.rfind("tcp:", 0) == 0)
        return parse_host_port(text.substr(4));
    return parse_host_port(text);
}

void RpcClient::connect(const std::string &endpoint_text, const std::string &token, int timeout_ms,
                        const std::atomic<bool> *cancel) {
    net::initialize();
    if (cancel != nullptr && cancel->load())
        throw RpcError(err::Timeout, "cancelled");
    Endpoint ep;
    std::string error;
    if (!parse_endpoint(endpoint_text, ep, &error))
        throw RpcError(err::InvalidRequest, error);
    socket_ = ep.kind == Endpoint::Kind::Unix ? net::Socket::connect_unix(ep.path, &error)
                                               : net::Socket::connect_tcp(ep.host, ep.port, &error);
    if (!socket_.valid())
        throw RpcError(err::Internal, error, nullptr, true);
    socket_.set_nonblocking(true);
    hello_ = call("hello",
                  {{"token", token}, {"client", std::string("xo-cpp/") + kExtensionVersion},
                   {"protocol_version", kProtocolVersion}},
                  timeout_ms, cancel);
}

void RpcClient::close() {
    socket_.close();
    reader_ = FrameReader{};
}

json RpcClient::read_message(int timeout_ms, const std::atomic<bool> *cancel) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    char buffer[65536];
    while (true) {
        if (cancel != nullptr && cancel->load()) {
            close();
            throw RpcError(err::Timeout, "cancelled");
        }
        if (auto body = reader_.next()) {
            json msg = json::parse(*body, nullptr, false);
            if (msg.is_discarded()) {
                close();
                throw RpcError(err::ParseError, "invalid JSON from server", nullptr, true);
            }
            return msg;
        }
        if (reader_.failed()) {
            close();
            throw RpcError(err::ParseError, "frame from server is too large", nullptr, true);
        }
        int remaining = -1;
        if (timeout_ms >= 0) {
            remaining = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())
                    .count());
            if (remaining <= 0)
                throw RpcError(err::Timeout, "timed out waiting for the editor to reply");
        }
        int wait_ms = remaining;
        if (cancel != nullptr) {
            wait_ms = (remaining < 0) ? 100 : std::min(remaining, 100);
        }
        if (!net::wait_readable(socket_, wait_ms))
            continue;
        long n = socket_.recv_some(buffer, sizeof(buffer));
        if (n == -2)
            continue;
        if (n <= 0) {
            close();
            throw RpcError(err::Internal, "connection closed by the editor", nullptr, true);
        }
        reader_.feed(buffer, static_cast<std::size_t>(n));
    }
}

json RpcClient::call(const std::string &method, json params, int timeout_ms, const std::atomic<bool> *cancel) {
    if (!socket_.valid())
        throw RpcError(err::Internal, "not connected", nullptr, true);
    if (cancel != nullptr && cancel->load())
        throw RpcError(err::Timeout, "cancelled");
    const std::int64_t id = next_id_++;
    const std::string frame = encode_frame(make_request(id, method, std::move(params)).dump());
    if (!socket_.send_all(frame.data(), frame.size(), timeout_ms)) {
        close();
        throw RpcError(err::Internal, "cannot send request: " + net::last_error_string(), nullptr, true);
    }
    while (true) {
        json msg = read_message(timeout_ms, cancel);
        if (!msg.contains("id")) {
            if (on_notification)
                on_notification(msg);
            continue;
        }
        if (msg["id"] != id)
            continue;
        if (msg.contains("error")) {
            const json &e = msg["error"];
            throw RpcError(e.value("code", err::Generic), e.value("message", std::string("unknown error")),
                           e.contains("data") ? e["data"] : json(nullptr));
        }
        return msg.value("result", json(nullptr));
    }
}

bool RpcClient::read_notification(json &out, int timeout_ms) {
    try {
        while (true) {
            json msg = read_message(timeout_ms);
            if (!msg.contains("id")) {
                out = std::move(msg);
                return true;
            }
        }
    } catch (const RpcError &e) {
        if (e.code() == err::Timeout)
            return false;
        throw;
    }
}

} // namespace xo
