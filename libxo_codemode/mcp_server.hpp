// Stdio Model Context Protocol (MCP) server exposing xo_search, xo_inspect,
// and xo_execute over newline-delimited JSON-RPC 2.0.
#pragma once

#include <atomic>
#include <istream>
#include <ostream>
#include <string>

#include "catalog.hpp"
#include "instance_session.hpp"
#include "js_runtime.hpp"
#include "protocol.hpp"

namespace xo::codemode {

struct McpServerConfig {
    AccessPolicy policy;
    int default_inspect_timeout_ms = 30000;
    int default_execute_timeout_ms = 60000;
    bool verbose = false;
};

class McpServer {
public:
    McpServer(RpcTransport &transport, McpServerConfig config = {}, const Catalog &catalog = Catalog::shared());

    /// Runs the newline-delimited JSON-RPC 2.0 loop until `in` reaches EOF.
    /// Spawns a dedicated reader thread so `notifications/cancelled` interrupts
    /// in-flight JS/RPC execution immediately.
    void run(std::istream &in, std::ostream &out);

    /// Handles a single JSON-RPC request synchronously (convenient for unit tests).
    /// Returns null json for notifications that expect no reply.
    json handle_message(const json &msg, const std::atomic<bool> *cancel = nullptr);

private:
    json handle_initialize(const json &params);
    json handle_tools_list() const;
    json handle_tools_call(const json &params, const std::atomic<bool> *cancel);
    json handle_xo_search(const json &args) const;
    json handle_xo_js(const json &args, bool read_only, int default_timeout, int max_timeout,
                      const std::atomic<bool> *cancel);

    std::string build_instructions() const;
    bool supports_structured_content() const;

    RpcTransport &transport_;
    McpServerConfig config_;
    const Catalog &catalog_;
    JsRuntime runtime_;
    std::string negotiated_version_ = "2025-06-18";
};

} // namespace xo::codemode
