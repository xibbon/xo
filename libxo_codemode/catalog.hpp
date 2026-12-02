// Code-Mode tool catalog and summary-first discovery engine.
#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "protocol.hpp"

namespace xo::codemode {

struct AccessPolicy {
    bool read_only = false;
    bool no_eval = false;
    bool allow_quit = false;
};

struct NamespaceInfo {
    std::string name;
    std::string description;
    std::string instructions;
};

struct ToolInfo {
    std::string name;
    std::string method; // empty for client-side helpers
    std::string namespace_name;
    std::string effect; // read | state_change | undoable_change | protected_operation
    std::string opt_in; // empty unless gated (e.g. "allow_quit")
    std::string batch_capability; // empty | undoable | read_only | side_effect
    std::string description;
    json input_schema;
    json output_schema;
    json defaults;
    std::vector<std::string> variant_fields;
    std::unordered_map<std::string, std::string> variant_types;
    std::vector<std::string> image_fields;
    std::vector<std::string> cli_aliases;
    std::vector<std::string> arg_names;
    bool has_is_nil = false;
    bool is_eval = false;

    bool is_wire_method() const { return !method.empty(); }
};

/// Levenshtein edit distance (ASCII case-insensitive).
int edit_distance_ci(const std::string &a, const std::string &b);

/// Returns up to `max_results` nearest candidate strings with edit distance <= `max_distance`.
std::vector<std::string> nearest_matches(const std::string &needle, const std::vector<std::string> &candidates,
                                         int max_distance = 3, std::size_t max_results = 3);

class Catalog {
public:
    Catalog();

    static const Catalog &shared();

    const std::string &version() const { return version_; }

    bool is_visible(const ToolInfo &tool, const AccessPolicy &policy) const;

    const ToolInfo *find_tool(const std::string &name, const AccessPolicy &policy = {}) const;
    const NamespaceInfo *find_namespace(const std::string &name) const;

    const std::vector<ToolInfo> &tools() const { return tools_; }
    const std::vector<NamespaceInfo> &namespaces() const { return namespaces_; }

    /// Summary-only tokenized keyword search.
    json search(const std::string &query, const std::optional<std::string> &namespace_filter,
                const std::optional<std::string> &effect_filter, int limit, const AccessPolicy &policy = {}) const;

    /// Batch-describe 1..10 tools with full schemas and metadata.
    json describe_tools(const std::vector<std::string> &names, const AccessPolicy &policy = {}) const;

    /// Describe a single namespace with its workflow instructions and tool summaries.
    json describe_namespace(const std::string &name, const AccessPolicy &policy = {}) const;

    /// List all namespaces with descriptions and visible tool counts.
    json list_namespaces(const AccessPolicy &policy = {}) const;

    /// Sorted summary array for ALL_TOOLS.
    json all_tool_summaries(const AccessPolicy &policy = {}) const;

    std::vector<std::string> visible_tool_names(const AccessPolicy &policy = {}) const;

private:
    std::string version_;
    std::vector<NamespaceInfo> namespaces_;
    std::vector<ToolInfo> tools_;
    std::unordered_map<std::string, std::size_t> tool_index_;
    std::unordered_map<std::string, std::size_t> namespace_index_;
};

} // namespace xo::codemode
