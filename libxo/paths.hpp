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

/// Relative path from an addon directory (addons/xo) to a platform's bundled xo
/// executable, e.g. "cli/macos-universal/xo" or "cli/windows-x86_64/xo.exe".
/// Empty for unknown platforms.
std::filesystem::path bundled_cli_relative_path(const std::string &platform);

/// Relative path from an addon directory (addons/xo) to this host's bundled xo
/// executable, e.g. "cli/macos-universal/xo" or "cli/windows-x86_64/xo.exe".
/// Empty on an unknown architecture.
std::filesystem::path bundled_cli_relative_path();

/// Relative path from an addon directory (addons/xo) to the obfuscated
/// libruntime payload for a given platform (e.g. "bin/libruntime.linux-x86_64.so",
/// "bin/libruntime.windows-x86_64.dll"). Empty for macOS (which ships directly
/// under cli/macos-universal/xo) or unknown platforms.
std::filesystem::path bundled_runtime_payload_relative_path(const std::string &platform);

/// Relative path from an addon directory (addons/xo) to this host's obfuscated
/// libruntime payload, or empty on macOS / unknown architectures.
std::filesystem::path bundled_runtime_payload_relative_path();

/// True when `decoded` exists and its bytes are the exact bitwise-NOT (~b) of
/// `payload`.
bool matches_inverted_file(const std::filesystem::path &payload, const std::filesystem::path &decoded);

/// Reverses the bitwise-NOT obfuscation on `payload` and writes the decoded
/// executable atomically to `dest` (creating parent directories and ensuring
/// execute permissions on POSIX). No-op (aside from ensure_executable) when
/// `dest` already matches `~payload`.
bool unpack_inverted_file(const std::filesystem::path &payload, const std::filesystem::path &dest,
                          std::string *error = nullptr);

/// Ensures the given platform's bundled xo CLI exists at
/// `addon_dir / bundled_cli_relative_path(platform)`. If an obfuscated payload
/// exists at `addon_dir / bundled_runtime_payload_relative_path(platform)`,
/// reverses the bitwise-NOT obfuscation into `cli/<platform>/xo[.exe]` (only
/// rewriting when missing or out of date), creates `cli/.gdignore` if absent,
/// and ensures execute permissions on POSIX. Falls back to an existing direct
/// CLI binary (e.g. macOS or dev builds). Returns the CLI path when present.
std::optional<std::filesystem::path> unpack_bundled_cli_for_platform(const std::filesystem::path &addon_dir,
                                                                     const std::string &platform,
                                                                     std::string *error = nullptr);

/// Ensures this host platform's bundled xo CLI is unpacked and executable.
std::optional<std::filesystem::path> ensure_bundled_cli_unpacked(const std::filesystem::path &addon_dir,
                                                                 std::string *error = nullptr);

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
