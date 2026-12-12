// The stored configuration (libxo/config.cpp).
#include <doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <utility>
#include <vector>

#include "config.hpp"
#include "paths.hpp"

namespace fs = std::filesystem;
using namespace xo;

namespace {

void set_env(const char *name, const std::string &value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// A private config folder through XO_CONFIG_DIR.
struct ConfigDir {
    fs::path path;
    std::string saved = get_env("XO_CONFIG_DIR").value_or("");
    ConfigDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("xo-config-test-" + std::to_string(rd()));
        fs::create_directories(path);
        set_env("XO_CONFIG_DIR", path_string(path));
    }
    ~ConfigDir() {
        set_env("XO_CONFIG_DIR", saved);
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void put(const std::string &text) { std::ofstream(path / "config.json", std::ios::binary) << text; }
    std::string text() {
        std::ifstream in(path / "config.json", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
};

fs::path make_executable(const fs::path &p) {
    std::ofstream(p, std::ios::binary) << "#!/bin/sh\n";
    fs::permissions(p, fs::perms::owner_all);
    return p;
}

struct CleanAgentEnv {
    static constexpr const char *kVars[] = {
        "XDG_CONFIG_HOME",     "CLAUDE_CONFIG_DIR", "CODEX_HOME",   "OPENCODE_CONFIG",
        "OPENCODE_CONFIG_DIR", "HERMES_HOME",       "COPILOT_HOME", "PI_CODING_AGENT_DIR",
        "DSH_HOME",
    };
    std::vector<std::pair<const char *, std::string>> saved;
    CleanAgentEnv() {
        for (const char *v : kVars) {
            saved.emplace_back(v, get_env(v).value_or(""));
            set_env(v, "");
        }
    }
    ~CleanAgentEnv() {
        for (const auto &[v, val] : saved)
            set_env(v, val);
    }
};

} // namespace

TEST_CASE("remember_cli_path adds the key and keeps the other settings") {
    ConfigDir dir;
    CHECK(config_file() == dir.path / "config.json");
    const fs::path exe = make_executable(dir.path / "xo");
    CHECK(!stored_cli_path());

    remember_cli_path(exe); // no file yet
    CHECK(stored_cli_path() == exe);

    dir.put("{\"godot\": \"/Applications/Godot.app\"}");
    remember_cli_path(exe);
    const json config = load_config();
    CHECK(config.value("godot", "") == "/Applications/Godot.app");
    CHECK(config.value("xo_cli", "") == path_string(exe));
    for (const auto &e : fs::directory_iterator(dir.path))
        CHECK(e.path().filename().string().find(".tmp-") == std::string::npos);
}

TEST_CASE("a config file that xo cannot read is never replaced") {
    ConfigDir dir;
    const std::string broken = "{\"godot\": \"/Applications/Godot.app\",}";
    dir.put(broken);
    CHECK(!read_config());
    CHECK(load_config().empty());
    remember_cli_path(make_executable(dir.path / "xo"));
    CHECK(dir.text() == broken);
    CHECK_THROWS(load_config_for_change());
}

TEST_CASE("an xo_cli value of the wrong type is ignored, then corrected") {
    ConfigDir dir;
    const fs::path exe = make_executable(dir.path / "xo");
    for (const char *text : {"{\"xo_cli\": null}", "{\"xo_cli\": 5}", "{\"xo_cli\": \"/no/such/xo\"}", "[1]", ""}) {
        dir.put(text);
        CHECK(!stored_cli_path());
    }
    dir.put("{\"xo_cli\": null}");
    remember_cli_path(exe);
    CHECK(stored_cli_path() == exe);
}

TEST_CASE("find_on_path returns the first executable, with its links") {
    ConfigDir dir;
    const std::string saved = get_env("PATH").value_or("");
    const fs::path a = dir.path / "a", b = dir.path / "b";
    fs::create_directories(a);
    fs::create_directories(b);
#ifdef _WIN32
    const char *name = "xo-path-test.exe";
    const char sep = ';';
#else
    const char *name = "xo-path-test";
    const char sep = ':';
    // A file that cannot run is not the command.
    std::ofstream(a / name) << "text";
#endif
    make_executable(b / name);
    set_env("PATH", path_string(a) + sep + path_string(b) + sep + saved);
    CHECK(find_on_path("xo-path-test") == b / name);
    CHECK(!find_on_path("xo-no-such-command"));
    set_env("PATH", saved);
}

TEST_CASE("config stores xo_on_path, default_skill_interface, and manual_mcp_managed preferences") {
    ConfigDir dir;
    const std::string saved_path = get_env("PATH").value_or("");
#ifdef _WIN32
    const fs::path exe = make_executable(dir.path / "xo.exe");
#else
    const fs::path exe = make_executable(dir.path / "xo");
#endif

    CHECK(!stored_cli_on_path());
    set_env("PATH", path_string(dir.path));
    remember_cli_path(exe, /*authoritative=*/true);
    CHECK(stored_cli_on_path());

    // A non-TTY run (Finder/Dock/agent subprocess) with minimal PATH must NOT
    // clear xo_on_path=true when xo_cli still points to the same executable.
    set_env("PATH", "");
    remember_cli_path(exe, /*authoritative=*/false);
    CHECK(stored_cli_on_path());
    remember_shell_env(/*authoritative=*/false);
    CHECK(stored_cli_on_path());

    // Switching xo_cli to a DIFFERENT executable (e.g. dev build) must NOT carry
    // over the previous binary's xo_on_path=true even from a non-TTY run.
#ifdef _WIN32
    const fs::path dev_exe = make_executable(dir.path / "dev-xo.exe");
#else
    const fs::path dev_exe = make_executable(dir.path / "dev-xo");
#endif
    remember_cli_path(dev_exe, /*authoritative=*/false);
    CHECK(!stored_cli_on_path());

    // Restore exe on PATH, then verify an authoritative interactive terminal run
    // DOES clear xo_on_path when xo is removed from PATH.
    set_env("PATH", path_string(dir.path));
    remember_cli_path(exe, /*authoritative=*/true);
    CHECK(stored_cli_on_path());
    set_env("PATH", "");
    remember_cli_path(exe, /*authoritative=*/true);
    CHECK(!stored_cli_on_path());
    set_env("PATH", saved_path);

    CHECK(!stored_default_skill_interface().has_value());
    remember_default_skill_interface("mcp");
    CHECK(stored_default_skill_interface() == std::optional<std::string>("mcp"));
    remember_default_skill_interface("cli");
    CHECK(stored_default_skill_interface() == std::optional<std::string>("cli"));
    // Invalid values are ignored on read.
    dir.put("{\"default_skill_interface\": \"bogus\"}");
    CHECK(!stored_default_skill_interface().has_value());

    // manual_mcp_managed round-trip.
    CHECK(!stored_manual_mcp_managed("cline:global"));
    remember_manual_mcp_managed("cline:global", true);
    CHECK(stored_manual_mcp_managed("cline:global"));
    CHECK(!stored_manual_mcp_managed("hermes:global"));
    remember_manual_mcp_managed("cline:global", false);
    CHECK(!stored_manual_mcp_managed("cline:global"));

    // agent_env_overrides captures absolute env overrides for GUI editor launches and ignores relative paths.
    CleanAgentEnv clean_env;
    const fs::path claude_dir = dir.path / "claude-env";
    set_env("CLAUDE_CONFIG_DIR", path_string(claude_dir));
    set_env("CODEX_HOME", "relative/codex");
    remember_cli_path(exe, /*authoritative=*/true);
    const auto ovr = stored_env_overrides();
    CHECK(ovr.count("CLAUDE_CONFIG_DIR") == 1);
    CHECK(ovr.at("CLAUDE_CONFIG_DIR") == claude_dir);
    CHECK(ovr.count("CODEX_HOME") == 0);
    // A subsequent non-TTY minimal-env call preserves previously captured overrides, and
    // adding a second override merges without erasing earlier ones.
    set_env("CLAUDE_CONFIG_DIR", "");
    remember_cli_path(exe, /*authoritative=*/false);
    CHECK(stored_env_overrides().count("CLAUDE_CONFIG_DIR") == 1);
    const fs::path codex_dir = dir.path / "codex-env";
    set_env("CODEX_HOME", path_string(codex_dir));
    remember_shell_env(/*authoritative=*/false);
    const auto merged = stored_env_overrides();
    CHECK(merged.count("CLAUDE_CONFIG_DIR") == 1);
    CHECK(merged.at("CLAUDE_CONFIG_DIR") == claude_dir);
    CHECK(merged.count("CODEX_HOME") == 1);
    CHECK(merged.at("CODEX_HOME") == codex_dir);

    // An interactive terminal run (authoritative=true) clears unset overrides.
    set_env("CODEX_HOME", "");
    remember_cli_path(exe, /*authoritative=*/true);
    CHECK(stored_env_overrides().empty());

    // Deleting the recorded xo_cli binary invalidates a stored xo_on_path hint.
    set_env("PATH", path_string(dir.path));
    remember_cli_path(exe, /*authoritative=*/true);
    CHECK(stored_cli_on_path());
    std::error_code rm_ec;
    fs::remove(exe, rm_ec);
    CHECK(!stored_cli_on_path());
    set_env("PATH", saved_path);
}

TEST_CASE("remember_shell_env captures xo_on_path and overrides without writing xo_cli") {
    ConfigDir dir;
    CleanAgentEnv clean_env;
    const std::string saved_path = get_env("PATH").value_or("");

    // With no xo on PATH and no override env vars, remember_shell_env does not create config.json.
    set_env("PATH", "");
    remember_shell_env(/*authoritative=*/true);
    CHECK(!fs::exists(config_file()));

    // With xo on PATH and an override env var set, remember_shell_env persists both without xo_cli.
#ifdef _WIN32
    make_executable(dir.path / "xo.exe");
#else
    make_executable(dir.path / "xo");
#endif
    const fs::path claude_dir = dir.path / "claude-shell";
    set_env("PATH", path_string(dir.path));
    set_env("CLAUDE_CONFIG_DIR", path_string(claude_dir));
    remember_shell_env(/*authoritative=*/true);
    CHECK(fs::exists(config_file()));
    CHECK(!stored_cli_path().has_value());
    CHECK(stored_cli_on_path());
    const auto ovr = stored_env_overrides();
    CHECK(ovr.count("CLAUDE_CONFIG_DIR") == 1);
    CHECK(ovr.at("CLAUDE_CONFIG_DIR") == claude_dir);

    // A subsequent non-TTY remember_shell_env() call preserves both xo_on_path and overrides.
    set_env("PATH", "");
    set_env("CLAUDE_CONFIG_DIR", "");
    remember_shell_env(/*authoritative=*/false);
    CHECK(stored_cli_on_path());
    CHECK(stored_env_overrides().count("CLAUDE_CONFIG_DIR") == 1);

    // An interactive terminal remember_shell_env() call clears both when PATH/env no longer have them.
    remember_shell_env(/*authoritative=*/true);
    CHECK(!stored_cli_on_path());
    CHECK(stored_env_overrides().empty());

    set_env("PATH", saved_path);
}
