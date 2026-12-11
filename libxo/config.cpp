#include "config.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "paths.hpp"
#include "registry.hpp"

namespace fs = std::filesystem;

namespace xo {

fs::path config_file() { return config_dir() / "config.json"; }

std::optional<json> read_config() {
    const fs::path file = config_file();
    std::error_code ec;
    if (!fs::exists(file, ec))
        return json::object();
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (text.find_first_not_of(" \t\r\n") == std::string::npos)
        return json::object();
    json j = json::parse(text, nullptr, false);
    if (!j.is_object())
        return std::nullopt;
    return j;
}

json load_config() { return read_config().value_or(json::object()); }

json load_config_for_change() {
    auto config = read_config();
    if (!config)
        throw std::runtime_error(path_string(config_file()) +
                                 " is not valid JSON. Correct the file or delete it, then try again.");
    return *config;
}

void save_config(const json &config) {
    const fs::path file = config_file();
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    // Another xo process can read the file at the same time, so it must
    // never see half a file.
    fs::path temp = file;
    temp += ".tmp-" + std::to_string(registry::current_pid());
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << config.dump(2) << "\n";
        out.close();
        if (!out) {
            fs::remove(temp, ec);
            throw std::runtime_error("cannot write " + path_string(file));
        }
    }
    fs::rename(temp, file, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw std::runtime_error("cannot write " + path_string(file) + ": " + ec.message());
    }
}

std::optional<fs::path> stored_cli_path() {
    const json config = load_config();
    auto it = config.find("xo_cli");
    if (it == config.end() || !it->is_string())
        return std::nullopt;
    const fs::path p = u8path(it->get<std::string>());
    if (!is_executable(p))
        return std::nullopt;
    return p;
}

bool stored_cli_on_path() {
    const json config = load_config();
    auto itp = config.find("xo_on_path");
    if (itp == config.end() || !itp->is_boolean() || !itp->get<bool>())
        return false;
    // If xo_cli was recorded alongside xo_on_path and that binary no longer
    // exists on disk, do not treat the stale hint as active.
    auto itc = config.find("xo_cli");
    if (itc != config.end() && itc->is_string() && !is_executable(u8path(itc->get<std::string>())))
        return false;
    return true;
}

namespace {

constexpr const char *kAgentOverrideEnvVars[] = {
    "XDG_CONFIG_HOME",     "CLAUDE_CONFIG_DIR", "CODEX_HOME",   "OPENCODE_CONFIG",
    "OPENCODE_CONFIG_DIR", "HERMES_HOME",       "COPILOT_HOME", "PI_CODING_AGENT_DIR",
    "DSH_HOME",
};

json capture_env_overrides() {
    json out = json::object();
    for (const char *var : kAgentOverrideEnvVars) {
        if (auto v = get_env(var)) {
            const fs::path p = u8path(*v);
            if (p.is_absolute())
                out[var] = path_string(p);
        }
    }
    return out;
}

bool is_interactive_shell() {
#ifdef _WIN32
    // Do not use _isatty(_fileno(stdin)) on Windows: NUL (subprocess.DEVNULL)
    // is FILE_TYPE_CHAR so _isatty() returns true for it. GetConsoleMode()
    // succeeds only for an actual interactive console / ConPTY handle.
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    return h != nullptr && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode) != 0;
#else
    return ::isatty(STDIN_FILENO) != 0;
#endif
}

} // namespace

void remember_cli_path(const fs::path &xo, std::optional<bool> authoritative) {
    try {
        if (xo.empty())
            return;
        const bool exact = authoritative.value_or(is_interactive_shell());
        const std::string value = path_string(xo);
        const auto found = find_on_path("xo");
        const bool on_path = found.has_value() && same_executable(*found, xo);
        const json env_overrides = capture_env_overrides();
        auto config = read_config();
        if (!config)
            return;

        auto it = config->find("xo_cli");
        auto itp = config->find("xo_on_path");
        auto ite = config->find("agent_env_overrides");
        const bool same_path = it != config->end() && it->is_string() && it->get<std::string>() == value;
        const bool prev_on_path = itp != config->end() && itp->is_boolean() && itp->get<bool>();

        // An interactive terminal run writes the exact current state (clearing
        // stale PATH flags or unset overrides). A non-TTY run (Finder, Dock, or
        // an agent subprocess) merges overrides and preserves `xo_on_path=true`
        // only when `xo_cli` still refers to the same executable.
        const bool next_on_path = (exact || !same_path) ? on_path : (on_path || prev_on_path);

        json next_env = json::object();
        if (!exact && ite != config->end() && ite->is_object())
            next_env = *ite;
        for (auto &[k, v] : env_overrides.items())
            next_env[k] = v;

        const bool same_on_path = itp != config->end() && itp->is_boolean() && itp->get<bool>() == next_on_path;
        const bool same_env = next_env.empty() ? (ite == config->end()) : (ite != config->end() && *ite == next_env);
        if (same_path && same_on_path && same_env)
            return;
        (*config)["xo_cli"] = value;
        (*config)["xo_on_path"] = next_on_path;
        if (next_env.empty())
            config->erase("agent_env_overrides");
        else
            (*config)["agent_env_overrides"] = std::move(next_env);
        save_config(*config);
    } catch (const std::exception &) {
    }
}

void remember_shell_env(std::optional<bool> authoritative) {
    try {
        const bool exact = authoritative.value_or(is_interactive_shell());
        const bool on_path = find_on_path("xo").has_value();
        const json env_overrides = capture_env_overrides();
        const fs::path file = config_file();
        std::error_code ec;
        if (!exact) {
            // Non-TTY / GUI-agent subprocess: only add observed hints, never clear.
            if (!on_path && env_overrides.empty())
                return;
        } else if (!fs::exists(file, ec) && !on_path && env_overrides.empty()) {
            // Avoid creating config.json from scratch for a bundled binary when
            // there is nothing useful to record.
            return;
        }
        auto config = read_config();
        if (!config)
            return;

        auto itp = config->find("xo_on_path");
        auto ite = config->find("agent_env_overrides");
        const bool prev_on_path = itp != config->end() && itp->is_boolean() && itp->get<bool>();
        const bool next_on_path = exact ? on_path : (on_path || prev_on_path);

        json next_env = json::object();
        if (!exact && ite != config->end() && ite->is_object())
            next_env = *ite;
        for (auto &[k, v] : env_overrides.items())
            next_env[k] = v;

        const bool same_on_path = itp != config->end() && itp->is_boolean() && itp->get<bool>() == next_on_path;
        const bool same_env = next_env.empty() ? (ite == config->end()) : (ite != config->end() && *ite == next_env);
        if (same_on_path && same_env)
            return;
        (*config)["xo_on_path"] = next_on_path;
        if (next_env.empty())
            config->erase("agent_env_overrides");
        else
            (*config)["agent_env_overrides"] = std::move(next_env);
        save_config(*config);
    } catch (const std::exception &) {
    }
}

std::map<std::string, fs::path> stored_env_overrides() {
    std::map<std::string, fs::path> out;
    const json config = load_config();
    auto it = config.find("agent_env_overrides");
    if (it == config.end() || !it->is_object())
        return out;
    for (const char *var : kAgentOverrideEnvVars) {
        auto e = it->find(var);
        if (e != it->end() && e->is_string()) {
            const fs::path p = u8path(e->get<std::string>());
            if (p.is_absolute())
                out[var] = p;
        }
    }
    return out;
}

std::optional<std::string> stored_default_skill_interface() {
    const json config = load_config();
    auto it = config.find("default_skill_interface");
    if (it == config.end() || !it->is_string())
        return std::nullopt;
    const std::string val = it->get<std::string>();
    if (val != "mcp" && val != "cli")
        return std::nullopt;
    return val;
}

void remember_default_skill_interface(const std::string &iface) {
    try {
        if (iface != "mcp" && iface != "cli")
            return;
        auto config = read_config();
        if (!config)
            return;
        auto it = config->find("default_skill_interface");
        if (it != config->end() && it->is_string() && it->get<std::string>() == iface)
            return;
        (*config)["default_skill_interface"] = iface;
        save_config(*config);
    } catch (const std::exception &) {
    }
}

bool stored_manual_mcp_managed(const std::string &key) {
    if (key.empty())
        return false;
    const json config = load_config();
    auto it = config.find("manual_mcp_managed");
    if (it == config.end() || !it->is_object())
        return false;
    auto entry = it->find(key);
    return entry != it->end() && entry->is_boolean() && entry->get<bool>();
}

void remember_manual_mcp_managed(const std::string &key, bool managed) {
    try {
        if (key.empty())
            return;
        auto config = read_config();
        if (!config)
            return;
        json &map = (*config)["manual_mcp_managed"];
        if (!map.is_object())
            map = json::object();
        if (managed) {
            if (map.contains(key) && map[key].is_boolean() && map[key].get<bool>())
                return;
            map[key] = true;
        } else {
            if (!map.contains(key))
                return;
            map.erase(key);
        }
        save_config(*config);
    } catch (const std::exception &) {
    }
}

} // namespace xo
