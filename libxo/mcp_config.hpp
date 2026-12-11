// Probes, surgically edits, and generates setup guidance for external coding
// agent MCP configuration files (JSON/JSONC, TOML, read-only YAML).
// Shared by the `xo` CLI and the Godot editor extension (`xoproto`).
#pragma once

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

#include "skills.hpp"

namespace xo::mcp_config {

/// Canonical MCP server key written by xoplat (distinct from Xogot's "xogot").
inline constexpr const char *kServerName = "godot-xo";

enum class Status {
    Unsupported,
    ScopeUnavailable,
    ManualSetup,
    ManualRegisteredCurrent,
    ManualRegisteredForOtherXo,
    NotRegistered,
    RegisteredCurrent,
    RegisteredForOtherXo,
    RegisteredCustomCurrent,
    RegisteredCustomForOtherXo,
    ParseError,
    ProbeError,
};

const char *status_name(Status status);

class McpConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ProbeResult {
    Status status = Status::NotRegistered;
    /// Resolved path on disk (empty for unprobeable host-global agents such as Cline).
    std::filesystem::path config_path;
    /// Human-readable display path (e.g. ".mcp.json", "~/.claude.json").
    std::string display_path;
    /// Command string extracted from the existing "godot-xo" entry, if present.
    std::string command;
    /// Diagnostic reason for ScopeUnavailable, ParseError, or ProbeError.
    std::string error;
    /// True when an existing entry matches xoplat's managed canonical shape.
    bool is_managed = false;
};

struct SetupGuidance {
    std::string client_id;
    std::string client_name;
    std::string display_path;
    /// Optional copyable CLI command (empty when client has no add-server CLI).
    std::string cli_command;
    /// Formatted JSON, TOML, or YAML config snippet.
    std::string snippet;
    /// "json", "toml", or "yaml".
    std::string snippet_format;
    /// Non-empty when this agent does not support MCP setup in the requested scope.
    std::string unavailable_reason;
    /// True for project-scoped configs where clients may prompt to trust the server.
    bool project_trust_note = false;
    /// True when a project config embeds a host-specific addons/xo/cli/<platform>/ path.
    bool platform_specific_path_note = false;
    /// True when a project config embeds a machine-local absolute xo path.
    bool local_path_note = false;
    /// True when the client reads its MCP configuration only at startup, so
    /// the user must restart it before the new server appears.
    bool restart_note = false;
};

/// Returns the command string that xoplat writes into an MCP config for this
/// context and scope ("xo" when on PATH, host-relative addons/xo/cli/<plat>/xo[.exe]
/// for bundled project scope, otherwise absolute xo_path).
std::string target_command(const skills::Context &ctx, skills::Scope scope, bool *out_platform_specific = nullptr,
                           bool *out_local_absolute = nullptr);

/// Read-only probe of an agent's MCP configuration. Takes no write lock and
/// does not enforce the write-only allowed-roots guard (so symlinked dotfiles
/// outside $HOME still probe cleanly).
ProbeResult probe(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope);

/// Registers or updates the managed "godot-xo" MCP server entry for an
/// automatic-config agent. Leaves custom entries and syntax-broken files
/// untouched (returning their probed status). Throws McpConfigError on write,
/// lock, or allowed-root failures.
ProbeResult register_server(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope);

/// Removes a managed "godot-xo" MCP server entry for an automatic-config agent.
/// Leaves custom entries and syntax-broken files untouched. Throws
/// McpConfigError on write, lock, or allowed-root failures.
ProbeResult unregister_server(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope);

/// Generates copyable setup guidance (config path, optional CLI command, and
/// formatted snippet) for a specific agent, or for "Other (.mcp.json)" when
/// agent is null.
SetupGuidance setup_guidance(const skills::Context &ctx, const skills::Agent *agent, skills::Scope scope);

/// Returns the config.json key used to track "user manages the server" for
/// unprobeable manual agents (global-keyed for global-only agents like Cline,
/// scope/project-keyed otherwise).
std::string manual_managed_key(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope);

/// True when another currently-installed Interface::Mcp agent in the same scope
/// targets the exact same canonical MCP config file (e.g. shared project .mcp.json).
bool shares_config_with_other_installed_mcp(const skills::Context &ctx, const skills::Agent &agent,
                                            skills::Scope scope);

} // namespace xo::mcp_config
