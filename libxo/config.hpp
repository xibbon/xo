// The stored xo configuration (config_dir()/config.json). The CLI and the
// editor extension both read it.
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>

#include "protocol.hpp"

namespace xo {

std::filesystem::path config_file();

/// The configuration. An empty object when there is no file. Nothing when
/// the file is there but is not a JSON object.
std::optional<json> read_config();

/// The configuration for a reader: an empty object when the file is missing
/// or not valid.
json load_config();

/// The configuration for a change. Throws std::runtime_error when the file is
/// not valid, so a change never replaces settings that xo cannot read.
json load_config_for_change();

/// Writes the configuration to a temporary file, then renames it into place.
/// Throws std::runtime_error.
void save_config(const json &config);

/// The xo executable that the CLI stored ("xo_cli"), when it is still there.
std::optional<std::filesystem::path> stored_cli_path();

/// True when the stored xo executable was on the user's shell PATH ("xo_on_path").
bool stored_cli_on_path();

/// Stores the path of the xo executable ("xo_cli"), whether it was found on
/// PATH ("xo_on_path"), and active shell config-override env vars
/// ("agent_env_overrides"). The editor dialog reads these so Finder/Dock
/// launches with minimal PATH/env agree with the CLI.
/// When `authoritative` is true (default: stdin is an interactive TTY), the
/// stored values are replaced with the exact current environment so unset
/// overrides or a removed PATH entry are cleared. When false (non-TTY /
/// Finder / Dock / agent subprocess), existing shell hints are preserved
/// (merge-only for overrides, and `xo_on_path` is preserved when `xo_cli`
/// points to the same executable).
void remember_cli_path(const std::filesystem::path &xo, std::optional<bool> authoritative = std::nullopt);

/// Updates "xo_on_path" and "agent_env_overrides" without writing "xo_cli".
/// Used when running from a project-bundled addons/xo/cli/ binary so the
/// editor dialog still learns shell PATH and env overrides without overwriting
/// the user's global xo_cli path. Follows the same `authoritative` TTY rule.
void remember_shell_env(std::optional<bool> authoritative = std::nullopt);

/// Stored default interface for new skill installs ("mcp" or "cli"), if set.
std::optional<std::string> stored_default_skill_interface();
void remember_default_skill_interface(const std::string &iface);

/// Stored acknowledgement flag for unprobeable manual MCP agents (e.g. Cline),
/// persisted under "manual_mcp_managed" in config.json.
bool stored_manual_mcp_managed(const std::string &key);
void remember_manual_mcp_managed(const std::string &key, bool managed);

/// Stored shell config-directory override env vars (XDG_CONFIG_HOME,
/// CLAUDE_CONFIG_DIR, CODEX_HOME, OPENCODE_CONFIG, OPENCODE_CONFIG_DIR,
/// HERMES_HOME, COPILOT_HOME, PI_CODING_AGENT_DIR, DSH_HOME) captured when the
/// CLI ran, so Finder/Dock Godot editor launches match the user's shell
/// environment.
std::map<std::string, std::filesystem::path> stored_env_overrides();

} // namespace xo
