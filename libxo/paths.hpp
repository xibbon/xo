#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace xo {

/// Absolute, lexically normal path with symlinks resolved where the path exists.
/// Project paths are compared in this form (see BrokerService.normalizedPath).
std::string normalize_path(const std::string &path);

/// Walks up from start to the nearest directory that has project.godot.
std::optional<std::string> find_project_root(const std::filesystem::path &start);

/// Reads an environment variable. Returns nothing when it is unset or empty.
std::optional<std::string> get_env(const char *name);

/// Per-user configuration directory: XO_CONFIG_DIR when it is set, otherwise
/// ~/.config/xo, ~/Library/Application Support/xo, or %APPDATA%\xo.
std::filesystem::path config_dir();

/// Converts a UTF-8 string to a path (UTF-16 on Windows).
std::filesystem::path u8path(const std::string &s);
/// Converts a path to a UTF-8 string.
std::string path_string(const std::filesystem::path &p);

/// True when p is a regular file that the user can run.
bool is_executable(const std::filesystem::path &p);

/// The folders of PATH, in order.
std::vector<std::filesystem::path> path_dirs();

/// The first executable with this name in PATH (".exe" is added on Windows).
/// The result is absolute, and links are not resolved.
std::optional<std::filesystem::path> find_on_path(const std::string &name);

/// True when the two paths start the same executable: the same file through
/// links, or on Windows a Scoop shim and its target.
bool same_executable(const std::filesystem::path &a, const std::filesystem::path &b);

/// Resolves symlinks (and on Windows, reparse points via GetFinalPathNameByHandleW,
/// stripping the \\?\ or \\?\UNC\ prefix when safe). Returns p unchanged if
/// resolution fails.
std::filesystem::path resolve_real_path(const std::filesystem::path &p);

/// Platform directory name under addons/xo/cli/ for this host build
/// ("macos-universal", "linux-x86_64", "linux-arm64", "windows-x86_64",
/// "windows-arm64"), or "" on an unknown architecture.
const char *host_cli_platform();

/// Relative path from an addon directory (addons/xo) to this host's bundled xo
/// executable, e.g. "cli/macos-universal/xo" or "cli/windows-x86_64/xo.exe".
/// Empty on an unknown architecture.
std::filesystem::path bundled_cli_relative_path();

/// Returns addon_dir / bundled_cli_relative_path() when that file exists.
std::optional<std::filesystem::path> find_bundled_cli(const std::filesystem::path &addon_dir);

/// True when project_root/addons/xo/cli contains a bundled xo executable for
/// this host platform.
bool has_bundled_cli(const std::filesystem::path &project_root);

/// True when p is a bundled xo executable inside an addon's cli/<platform>/
/// folder (addons/xo/cli/<platform>/xo[.exe]).
bool is_bundled_cli_path(const std::filesystem::path &p);

/// Ensures the file has executable permission bits on POSIX systems (no-op on
/// Windows), copying execute bits only from the read bits the file already has.
/// Returns true when the file is executable afterward.
bool ensure_executable(const std::filesystem::path &p);

} // namespace xo
