// Finds Godot, installs the addon into projects and starts editor processes.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "config.hpp"
#include "protocol.hpp"
#include "skills.hpp"

namespace xo::cli {

struct GodotCandidate {
    std::string path;
    std::string source; // flag, env, config, path, platform
};

/// Godot executables in the order of preference. `explicit_path` comes from --godot.
std::vector<GodotCandidate> godot_candidates(const std::string &explicit_path);

/// Runs `<godot> --version` and returns the first line, or nothing on failure.
std::optional<std::string> godot_version(const std::string &executable);

/// Returns {major, minor} from a version string such as "4.7.stable.official".
std::pair<int, int> parse_version(const std::string &version);

/// The first candidate that runs and reports 4.4 or later. Throws XoError(15).
GodotCandidate require_godot(const std::string &explicit_path);

/// The absolute path of the running xo executable, with links resolved. Use
/// it to find the files that ship with xo.
std::filesystem::path self_executable();

/// Keeps argv[0], which shows the link that started xo.
void set_invoked_as(const char *argv0);

/// The path of this xo executable to show to other tools (skills, the
/// "xo_cli" setting). It is the path that stays the same after an update:
/// the `xo` on PATH when that is this executable, then the path that started
/// xo, then self_executable(). A Homebrew update removes the resolved path.
std::filesystem::path cli_path();

/// Stores cli_path() in config.json ("xo_cli"). Errors are ignored.
void remember_cli_path();

/// The addon directory shipped with xo (the one with xo.gdextension). Falls
/// back to the current working directory's project when xo was copied onto
/// PATH, excluding `exclude_addon` so a project never updates from itself.
std::optional<std::filesystem::path>
addon_source_dir(const std::optional<std::filesystem::path> &exclude_addon = std::nullopt);

/// The agent skill shipped with xo (the folder with SKILL.md). Also checks
/// project/addons/xo when xo was copied onto PATH.
std::optional<std::filesystem::path> skill_source_dir(const std::optional<std::string> &project = std::nullopt);

/// The context for the skill commands. `project` is the project root, when
/// there is one. Throws XoError when need_source is set and the shipped skill
/// is not found (remove does not need it).
skills::Context skill_context(const std::optional<std::string> &project, bool need_source);

struct AddonStatus {
    bool installed = false;
    bool up_to_date = false;
    std::string project_path;
    std::string addon_path;
    std::string source_path;
};

AddonStatus addon_status(const std::string &project_path);
AddonStatus install_addon(const std::string &project_path);
void remove_addon(const std::string &project_path);

/// A started process. `pid` is 0 when the start failed.
struct SpawnResult {
    std::int64_t pid = 0;
    std::string error;
};

/// Starts a detached process with extra environment variables. Its stdin is
/// /dev/null and its stdout and stderr go to log_file.
SpawnResult spawn_detached(const std::string &executable, const std::vector<std::string> &args,
                           const std::map<std::string, std::string> &env, const std::string &log_file);

/// True while a child started by spawn_detached is still running. It also
/// reaps the child when it has exited.
bool child_running(std::int64_t pid);

/// The last lines of a text file.
std::string tail_file(const std::string &path, int lines);

} // namespace xo::cli
