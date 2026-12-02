// Persistent lazy-connecting session to running Godot editor instances,
// abstracted behind RpcTransport for unit testing.
#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "protocol.hpp"
#include "registry.hpp"
#include "rpc_client.hpp"

namespace xo::codemode {

class RpcTransport {
public:
    virtual ~RpcTransport() = default;

    /// Executes a wire JSON-RPC method against the resolved Godot instance.
    /// Throws AdapterError on resolution, transport, cancellation, or remote errors.
    virtual json call(const std::string &method, const json &params, const std::optional<std::string> &app_override,
                      bool read_only, int timeout_ms, const std::atomic<bool> *cancel) = 0;

    /// Lists running Godot instances without requiring an active connection.
    virtual json list_instances() = 0;
};

struct SessionConfig {
    std::string app;
    std::string connect;
    std::string token;
    int default_timeout_ms = 30000;
};

class LiveInstanceSession : public RpcTransport {
public:
    explicit LiveInstanceSession(SessionConfig config = {}) : config_(std::move(config)) {}

    json call(const std::string &method, const json &params, const std::optional<std::string> &app_override,
              bool read_only, int timeout_ms, const std::atomic<bool> *cancel) override;

    json list_instances() override;

    /// Drops all cached editor connections.
    void reset();

private:
    InstanceDescriptor resolve_target(const std::optional<std::string> &app_override) const;
    RpcClient &ensure_connected(const InstanceDescriptor &desc, int timeout_ms, const std::atomic<bool> *cancel);
    void drop_connection(const std::string &key);

    struct CachedConnection {
        std::string endpoint;
        std::int64_t pid = 0;
        std::int64_t started_at = 0;
        std::string token;
        std::unique_ptr<RpcClient> client;
    };

    SessionConfig config_;
    std::map<std::string, CachedConnection> connections_;
};

} // namespace xo::codemode
