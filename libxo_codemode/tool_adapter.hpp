// Strict argument validation, effect gating, batch translation, image registry,
// and error prefix mapping for Code-Mode tool calls.
#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

#include "catalog.hpp"
#include "protocol.hpp"

namespace xo::codemode {

class AdapterError : public std::runtime_error {
public:
    AdapterError(std::string prefix, const std::string &message)
        : std::runtime_error(message), prefix_(std::move(prefix)) {}

    const std::string &prefix() const { return prefix_; }
    std::string prefixed() const { return prefix_ + ": " + what(); }

private:
    std::string prefix_;
};

struct ImageEntry {
    int id = 0;
    std::string mime_type = "image/png";
    std::string base64_data;
    int width = 0;
    int height = 0;
    std::size_t byte_length = 0;
};

class ImageRegistry {
public:
    /// Extracts base64 strings at `tool.image_fields` paths into this registry
    /// and replaces them in-place with lightweight `{ __xo_image_id, ... }` handles.
    void extract_from_result(const ToolInfo &tool, json &result);

    /// Replaces any `{ __xo_image_id }` object inside `value` with a concise text placeholder.
    json redact_for_text(const json &value) const;

    /// Resolves an image handle, shot object, screenshot result, or array of them into entries.
    /// Returns false with `error` if no image handle was found or an id is unknown.
    bool collect_images(const json &input, std::vector<ImageEntry> &out, std::string &error) const;

    const ImageEntry *find(int id) const;

private:
    int add_image(std::string base64_data, std::string mime_type, int width, int height);

    std::vector<ImageEntry> entries_;
};

struct PreparedCall {
    const ToolInfo *tool = nullptr;
    std::string method; // empty for client helpers
    json wire_params;
    bool is_read_only = false;
};

class ToolAdapter {
public:
    explicit ToolAdapter(const Catalog &catalog = Catalog::shared()) : catalog_(catalog) {}

    /// Validates, applies defaults, encodes Variants, enforces AccessPolicy, and
    /// translates xo_batch steps into wire JSON-RPC params.
    /// Throws AdapterError on validation or policy failure.
    PreparedCall prepare(const std::string &tool_name, const json &raw_args, const AccessPolicy &policy) const;

    /// Maps an RpcError from the editor/transport to a stable prefixed AdapterError.
    static AdapterError map_rpc_error(const RpcError &e);

private:
    const Catalog &catalog_;
};

} // namespace xo::codemode
