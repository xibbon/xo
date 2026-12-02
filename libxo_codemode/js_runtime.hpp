// Embedded QuickJS-ng sandbox for executing Code-Mode JavaScript workflows.
#pragma once

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "catalog.hpp"
#include "instance_session.hpp"
#include "protocol.hpp"
#include "tool_adapter.hpp"

namespace xo::codemode {

struct JsExecOptions {
    AccessPolicy policy;
    std::optional<std::string> app;
    int timeout_ms = 60000;
    std::size_t memory_limit_bytes = 64u * 1024u * 1024u;
    std::size_t stack_limit_bytes = 1u * 1024u * 1024u;
    std::size_t max_text_bytes = 256u * 1024u;
    std::size_t max_images = 8;
    const std::atomic<bool> *cancel = nullptr;
};

struct JsExecResult {
    bool is_error = false;
    std::string error_message;
    std::vector<std::string> text_blocks;
    std::vector<ImageEntry> images;
    json return_value = nullptr;
    bool has_return_value = false;
    bool truncated_text = false;
    bool truncated_images = false;
};

class JsRuntime {
public:
    JsRuntime(RpcTransport &transport, const Catalog &catalog = Catalog::shared());

    /// Runs `code` inside a fresh QuickJS-ng runtime/context with injected globals
    /// (`tools`, `searchTools`, `describeTool`, `describeNamespace`, `ALL_TOOLS`,
    /// `text`, `console`, `image`, `tempPath`).
    JsExecResult execute(const std::string &code, const JsExecOptions &opts);

private:
    RpcTransport &transport_;
    const Catalog &catalog_;
    ToolAdapter adapter_;
};

} // namespace xo::codemode
