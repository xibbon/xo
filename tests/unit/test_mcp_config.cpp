// MCP config probing, surgical JSONC/TOML editing, YAML probing, ownership
// classification, env-override roots, locking, and setup guidance.
#include <doctest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "mcp_config.hpp"
#include "paths.hpp"
#include "skills.hpp"

namespace xo::mcp_config::detail {
void set_before_replace_hook(std::function<void(const std::filesystem::path &)> hook);
}

namespace fs = std::filesystem;
using nlohmann::json;
using namespace xo;
using namespace xo::mcp_config;

namespace {

void set_env_var(const char *name, const std::string &value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty())
        unsetenv(name);
    else
        setenv(name, value.c_str(), 1);
#endif
}

struct ScopedRuntimeDir {
    fs::path dir;
    std::string saved;
    ScopedRuntimeDir() {
        saved = get_env("XO_RUNTIME_DIR").value_or("");
        std::random_device rd;
        dir = fs::temp_directory_path() / ("xo-mcp-rt-" + std::to_string(rd()));
        fs::create_directories(dir);
        set_env_var("XO_RUNTIME_DIR", path_string(dir));
    }
    ~ScopedRuntimeDir() {
        set_env_var("XO_RUNTIME_DIR", saved);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

struct TempDir {
    fs::path path;
    explicit TempDir(const char *prefix = "xo-mcp-test-") {
        std::random_device rd;
        path = fs::temp_directory_path() / (std::string(prefix) + std::to_string(rd()));
        fs::create_directories(path);
        path = fs::canonical(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_bytes(const fs::path &p, const std::string &data) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string read_bytes(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string current_host_bundled_command() {
#if defined(__APPLE__)
    return "addons/xo/cli/macos-universal/xo";
#elif defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
    return "addons/xo/cli/windows-arm64/xo.exe";
#else
    return "addons/xo/cli/windows-x86_64/xo.exe";
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "addons/xo/cli/linux-arm64/xo";
#else
    return "addons/xo/cli/linux-x86_64/xo";
#endif
}

std::string foreign_host_bundled_command() {
#if defined(__APPLE__)
    return "addons/xo/cli/linux-x86_64/xo";
#else
    return "addons/xo/cli/macos-universal/xo";
#endif
}

struct McpFixture {
    ScopedRuntimeDir rt;
    TempDir tmp;
    skills::Context ctx;

    McpFixture() {
        fs::create_directories(tmp.path / "home");
        fs::create_directories(tmp.path / "project");
        write_bytes(tmp.path / "project" / "project.godot", "[gd_resource]\n");
        const fs::path src = tmp.path / "skill-src" / "godot-xo";
        write_bytes(src / "SKILL.md", "---\nname: godot-xo\nmetadata:\n  xo-version: \"{{xo_version}}\"\n---\n"
                                      "<!--xo-mcp-only-->MCP<!--/xo-mcp-only-->"
                                      "<!--xo-cli-only-->CLI<!--/xo-cli-only-->\n");
        ctx.source_dir = src;
        ctx.home = tmp.path / "home";
        ctx.project_root = tmp.path / "project";
        ctx.version = "1.2.0";
#ifdef _WIN32
        ctx.xo_path = tmp.path / "bin" / "xo.exe";
#else
        ctx.xo_path = tmp.path / "bin" / "xo";
#endif
        write_bytes(ctx.xo_path, "stub");
        ctx.xo_on_path = false;
        ctx.bundled_cli = false;
    }

    const skills::Agent &agent(const char *id) const {
        const auto *a = skills::find_agent(id);
        REQUIRE(a != nullptr);
        return *a;
    }
};

} // namespace

TEST_CASE("mcp config target_command prioritizes PATH, bundled project CLI, then absolute path") {
    McpFixture f;

    bool plat = false, local = false;
    f.ctx.xo_on_path = true;
    f.ctx.bundled_cli = true;
    CHECK(target_command(f.ctx, skills::Scope::Project, &plat, &local) == "xo");
    CHECK(!plat);
    CHECK(!local);
    CHECK(target_command(f.ctx, skills::Scope::Global, &plat, &local) == "xo");
    CHECK(!plat);
    CHECK(!local);

    f.ctx.xo_on_path = false;
    f.ctx.bundled_cli = true;
    CHECK(target_command(f.ctx, skills::Scope::Project, &plat, &local) == current_host_bundled_command());
    CHECK(plat);
    CHECK(!local);
    // Global scope never embeds a project-relative bundled CLI path.
    CHECK(target_command(f.ctx, skills::Scope::Global, &plat, &local) == path_string(f.ctx.xo_path));
    CHECK(!plat);
    CHECK(local);

    f.ctx.bundled_cli = false;
    CHECK(target_command(f.ctx, skills::Scope::Project, &plat, &local) == path_string(f.ctx.xo_path));
    CHECK(!plat);
    CHECK(local);
}

TEST_CASE("mcp config standard JSON register, update, unregister across automatic agents") {
    McpFixture f;
    const auto &claude = f.agent("claude");
    const auto &gemini = f.agent("gemini");
    const auto &cursor = f.agent("cursor");
    const auto &qwen = f.agent("qwen");
    const auto &pi = f.agent("pi");

    // Initial state: NotRegistered.
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(mcp_config::probe(f.ctx, gemini, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(mcp_config::probe(f.ctx, cursor, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(mcp_config::probe(f.ctx, qwen, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(mcp_config::probe(f.ctx, pi, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(mcp_config::probe(f.ctx, pi, skills::Scope::Global).status == Status::NotRegistered);

    // Cursor global MCP is unsupported/unavailable.
    CHECK(mcp_config::probe(f.ctx, cursor, skills::Scope::Global).status == Status::ScopeUnavailable);
    CHECK_THROWS_AS(register_server(f.ctx, cursor, skills::Scope::Global), McpConfigError);

    // Register Claude project (.mcp.json) and global (~/.claude.json).
    auto p_proj = register_server(f.ctx, claude, skills::Scope::Project);
    CHECK(p_proj.status == Status::RegisteredCurrent);
    CHECK(p_proj.is_managed);
    CHECK(p_proj.command == path_string(f.ctx.xo_path));
    CHECK(fs::exists(*f.ctx.project_root / ".mcp.json"));

    // No lock files left in the project directory!
    for (const auto &entry : fs::directory_iterator(*f.ctx.project_root)) {
        CHECK(entry.path().filename().string().find("lock") == std::string::npos);
    }

    // Register Pi project (.pi/mcp.json) and global (~/.pi/agent/mcp.json).
    CHECK(register_server(f.ctx, pi, skills::Scope::Project).status == Status::RegisteredCurrent);
    CHECK(fs::exists(*f.ctx.project_root / ".pi" / "mcp.json"));
    CHECK(register_server(f.ctx, pi, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(fs::exists(f.ctx.home / ".pi" / "agent" / "mcp.json"));

    // Register Claude global into pre-existing ~/.claude.json without losing unrelated keys.
    write_bytes(f.ctx.home / ".claude.json",
                "{\n  \"numStartups\": 42,\n  \"mcpServers\": {\n    \"other\": {\"command\": \"npx\", \"args\": []}\n  }\n}\n");
    CHECK(register_server(f.ctx, claude, skills::Scope::Global).status == Status::RegisteredCurrent);
    json doc = json::parse(read_bytes(f.ctx.home / ".claude.json"));
    CHECK(doc["numStartups"] == 42);
    CHECK(doc["mcpServers"]["other"]["command"] == "npx");
    CHECK(doc["mcpServers"][kServerName]["command"] == path_string(f.ctx.xo_path));
    CHECK(doc["mcpServers"][kServerName]["args"] == json::array({"mcp"}));

    // Switch to a different xo on PATH -> old absolute path becomes RegisteredForOtherXo,
    // and register_server updates it in place to bare "xo".
    f.ctx.xo_path = f.tmp.path / "bin-new" / "xo";
    write_bytes(f.ctx.xo_path, "stub");
    f.ctx.xo_on_path = true;
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Global).status == Status::RegisteredForOtherXo);
    auto updated = register_server(f.ctx, claude, skills::Scope::Global);
    CHECK(updated.status == Status::RegisteredCurrent);
    CHECK(updated.command == "xo");
    CHECK(updated.is_managed);

    // Unregister removes only godot-xo and keeps sibling keys intact.
    auto removed = unregister_server(f.ctx, claude, skills::Scope::Global);
    CHECK(removed.status == Status::NotRegistered);
    json after = json::parse(read_bytes(f.ctx.home / ".claude.json"));
    CHECK(after["numStartups"] == 42);
    CHECK(after["mcpServers"].contains("other"));
    CHECK(!after["mcpServers"].contains(kServerName));
}

TEST_CASE("mcp config ownership rules: bare xo, claude mcp add shape, custom, and bundled CLI") {
    McpFixture f;
    const auto &claude = f.agent("claude");
    const fs::path mcp_json = *f.ctx.project_root / ".mcp.json";

    // 1. Bare "xo" is managed (RegisteredCurrent when xo_on_path, RegisteredForOtherXo otherwise).
    write_bytes(mcp_json, R"({
  "mcpServers": {
    "godot-xo": {
      "command": "xo",
      "args": ["mcp"]
    }
  }
}
)");
    f.ctx.xo_on_path = true;
    auto p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredCurrent);
    CHECK(p.is_managed);

    f.ctx.xo_on_path = false;
    p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredForOtherXo);
    CHECK(p.is_managed);

    // 2. `claude mcp add` shape with type="stdio" and empty env={} is managed!
    write_bytes(mcp_json, R"({
  "mcpServers": {
    "godot-xo": {
      "type": "stdio",
      "command": "xo",
      "args": ["mcp"],
      "env": {}
    }
  }
}
)");
    f.ctx.xo_on_path = true;
    p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredCurrent);
    CHECK(p.is_managed);

    // 3. Non-empty env makes entry custom and immune to register_server / unregister_server.
    const std::string custom_env = R"({
  "mcpServers": {
    "godot-xo": {
      "type": "stdio",
      "command": "xo",
      "args": ["mcp"],
      "env": { "XO_LOG": "debug" }
    }
  }
}
)";
    write_bytes(mcp_json, custom_env);
    p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredCustomCurrent);
    CHECK(!p.is_managed);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCustomCurrent);
    CHECK(read_bytes(mcp_json) == custom_env);
    CHECK(unregister_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCustomCurrent);
    CHECK(read_bytes(mcp_json) == custom_env);

    // 4. Extra args (--read-only) -> custom, untouched.
    const std::string custom_args = R"({
  "mcpServers": {
    "godot-xo": {
      "command": "xo",
      "args": ["mcp", "--read-only"]
    }
  }
}
)";
    write_bytes(mcp_json, custom_args);
    f.ctx.xo_on_path = false;
    p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredCustomForOtherXo);
    CHECK(!p.is_managed);
    CHECK(unregister_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCustomForOtherXo);
    CHECK(read_bytes(mcp_json) == custom_args);

    // 5. Foreign-platform bundled CLI path is custom and never overwritten/deleted.
    const std::string foreign_bundled = std::string("{\n  \"mcpServers\": {\n    \"godot-xo\": {\n      \"command\": \"") +
                                        foreign_host_bundled_command() +
                                        "\",\n      \"args\": [\"mcp\"]\n    }\n  }\n}\n";
    write_bytes(mcp_json, foreign_bundled);
    p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredCustomForOtherXo);
    CHECK(!p.is_managed);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCustomForOtherXo);
    CHECK(read_bytes(mcp_json) == foreign_bundled);

    // 6. Host-platform bundled CLI path is managed: RegisteredForOtherXo when missing on disk,
    // and RegisteredCurrent once the bundled binary exists in the project.
    f.ctx.xo_on_path = false;
    f.ctx.bundled_cli = true;
    const std::string host_bundled = std::string("{\n  \"mcpServers\": {\n    \"godot-xo\": {\n      \"command\": \"") +
                                     current_host_bundled_command() +
                                     "\",\n      \"args\": [\"mcp\"]\n    }\n  }\n}\n";
    write_bytes(mcp_json, host_bundled);
    p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredForOtherXo);
    CHECK(p.is_managed);

    write_bytes(*f.ctx.project_root / current_host_bundled_command(), "stub");
    p = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredCurrent);
    CHECK(p.is_managed);
}

TEST_CASE("mcp config surgical JSONC preserves comments, trailing commas, BOM, CRLF, and indentation") {
    McpFixture f;
    const auto &claude = f.agent("claude");
    f.ctx.xo_on_path = true;
    const fs::path mcp_json = *f.ctx.project_root / ".mcp.json";

    // UTF-8 BOM + CRLF + 4-space indent + block comment + trailing // comment on last member.
    const std::string original =
        "\xEF\xBB\xBF{\r\n"
        "    /* header comment */\r\n"
        "    \"mcpServers\": {\r\n"
        "        \"existing\": {\r\n"
        "            \"command\": \"node\",\r\n"
        "            \"args\": [\"srv.js\"],\r\n"
        "        } // keep this trailing comment!\r\n"
        "    }\r\n"
        "}\r\n";
    write_bytes(mcp_json, original);

    auto reg = register_server(f.ctx, claude, skills::Scope::Project);
    CHECK(reg.status == Status::RegisteredCurrent);
    const std::string after_add = read_bytes(mcp_json);
    CHECK(after_add.rfind("\xEF\xBB\xBF", 0) == 0);
    CHECK(after_add.find("\r\n") != std::string::npos);
    CHECK(after_add.find("/* header comment */") != std::string::npos);
    CHECK(after_add.find("// keep this trailing comment!") != std::string::npos);
    // 4-space indentation preserved for the inserted entry.
    CHECK(after_add.find("        \"godot-xo\": {\r\n            \"args\": [") != std::string::npos);

    // Unregistering godot-xo must keep the trailing // comment on "existing"!
    auto unreg = unregister_server(f.ctx, claude, skills::Scope::Project);
    CHECK(unreg.status == Status::NotRegistered);
    const std::string after_rem = read_bytes(mcp_json);
    CHECK(after_rem.rfind("\xEF\xBB\xBF", 0) == 0);
    CHECK(after_rem.find("/* header comment */") != std::string::npos);
    CHECK(after_rem.find("// keep this trailing comment!") != std::string::npos);
    CHECK(after_rem.find("\"existing\"") != std::string::npos);
    CHECK(after_rem.find("godot-xo") == std::string::npos);

    // Tab indentation preservation.
    const std::string tabbed = "{\n\t\"mcpServers\": {\n\t\t\"a\": {\"command\": \"x\"}\n\t}\n}\n";
    write_bytes(mcp_json, tabbed);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCurrent);
    const std::string tabbed_after = read_bytes(mcp_json);
    CHECK(tabbed_after.find("\t\t\"godot-xo\": {\n\t\t\t\"") != std::string::npos);
}

TEST_CASE("mcp config JSONC rejects malformed, duplicate, non-object, and deeply nested files without touching disk") {
    McpFixture f;
    const auto &claude = f.agent("claude");
    f.ctx.xo_on_path = true;
    const fs::path mcp_json = *f.ctx.project_root / ".mcp.json";

    auto check_parse_error_untouched = [&](const std::string &content) {
        write_bytes(mcp_json, content);
        CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::ParseError);
        CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::ParseError);
        CHECK(read_bytes(mcp_json) == content);
        CHECK(unregister_server(f.ctx, claude, skills::Scope::Project).status == Status::ParseError);
        CHECK(read_bytes(mcp_json) == content);
    };

    check_parse_error_untouched("{ broken json");
    check_parse_error_untouched("{\"mcpServers\": []}");
    check_parse_error_untouched("{\"mcpServers\": {}, \"mcpServers\": {}}");
    check_parse_error_untouched(
        "{\"mcpServers\": {\"godot-xo\": {\"command\": \"xo\", \"args\": [\"mcp\"]}, \"godot-xo\": {\"command\": \"xo\", \"args\": [\"mcp\"]}}}");

    // Nesting depth > 512.
    std::string deep;
    for (int i = 0; i < 600; ++i)
        deep += "{\"a\":";
    deep += "1";
    for (int i = 0; i < 600; ++i)
        deep += "}";
    check_parse_error_untouched(deep);

    // Empty/whitespace-only file is treated as NotRegistered and populated cleanly.
    write_bytes(mcp_json, "   \n\t\n");
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCurrent);
}

TEST_CASE("mcp config OpenCode supports opencode.jsonc, .opencode/, v2 mcp.servers, legacy mcp.<name>, and env overrides") {
    McpFixture f;
    const auto &oc = f.agent("opencode");
    f.ctx.xo_on_path = true;

    // 1. Fresh project register creates opencode.json using v2 mcp.servers.godot-xo.
    CHECK(register_server(f.ctx, oc, skills::Scope::Project).status == Status::RegisteredCurrent);
    const fs::path proj_json = *f.ctx.project_root / "opencode.json";
    REQUIRE(fs::exists(proj_json));
    json doc = json::parse(read_bytes(proj_json));
    CHECK(doc["mcp"]["servers"][kServerName]["type"] == "local");
    CHECK(doc["mcp"]["servers"][kServerName]["command"] == json::array({"xo", "mcp"}));
    fs::remove(proj_json);

    // 2. Existing opencode.jsonc is edited in place (no duplicate opencode.json created!).
    const fs::path proj_jsonc = *f.ctx.project_root / "opencode.jsonc";
    write_bytes(proj_jsonc, "{\n  // OpenCode project config\n  \"theme\": \"dark\",\n}\n");
    auto res = register_server(f.ctx, oc, skills::Scope::Project);
    CHECK(res.status == Status::RegisteredCurrent);
    CHECK(res.config_path == proj_jsonc);
    CHECK(!fs::exists(proj_json));
    CHECK(read_bytes(proj_jsonc).find("// OpenCode project config") != std::string::npos);
    fs::remove(proj_jsonc);

    // 3. Existing .opencode/opencode.jsonc is chosen when root files are absent.
    const fs::path nested_jsonc = *f.ctx.project_root / ".opencode" / "opencode.jsonc";
    write_bytes(nested_jsonc, "{\n  \"mcp\": {\n    \"servers\": {},\n    \"godot-xo\": {\n      \"type\": \"local\",\n      \"command\": [\"/old/xo\", \"mcp\"]\n    }\n  }\n}\n");
    // Legacy entry present alongside mcp.servers -> probed as RegisteredForOtherXo and updated IN PLACE!
    auto leg = mcp_config::probe(f.ctx, oc, skills::Scope::Project);
    CHECK(leg.status == Status::RegisteredForOtherXo);
    CHECK(leg.is_managed);
    auto leg_upd = register_server(f.ctx, oc, skills::Scope::Project);
    CHECK(leg_upd.status == Status::RegisteredCurrent);
    json leg_doc = json::parse(read_bytes(nested_jsonc));
    CHECK(leg_doc["mcp"][kServerName]["command"] == json::array({"xo", "mcp"}));
    CHECK(!leg_doc["mcp"]["servers"].contains(kServerName));
    CHECK(unregister_server(f.ctx, oc, skills::Scope::Project).status == Status::NotRegistered);
    json leg_after = json::parse(read_bytes(nested_jsonc));
    CHECK(!leg_after["mcp"].contains(kServerName));

    // 4. Global overrides: XDG_CONFIG_HOME, OPENCODE_CONFIG_DIR, OPENCODE_CONFIG (highest precedence).
    TempDir xdg("xo-xdg-"), oc_dir("xo-ocdir-"), oc_file_dir("xo-ocfile-");
    f.ctx.xdg_config_home = xdg.path;
    CHECK(register_server(f.ctx, oc, skills::Scope::Global).config_path == xdg.path / "opencode" / "opencode.json");

    f.ctx.opencode_config_dir = oc_dir.path;
    CHECK(register_server(f.ctx, oc, skills::Scope::Global).config_path == oc_dir.path / "opencode.json");

    f.ctx.opencode_config = oc_file_dir.path / "custom.jsonc";
    CHECK(register_server(f.ctx, oc, skills::Scope::Global).config_path == oc_file_dir.path / "custom.jsonc");
}

TEST_CASE("mcp config Codex TOML preserves comments, handles Windows paths, subtables, and syntax errors") {
    McpFixture f;
    const auto &codex = f.agent("codex");
    const fs::path toml = *f.ctx.project_root / ".codex" / "config.toml";

    // Pre-existing config with comment above another table.
    const std::string base =
        "model = \"gpt-5\"\n"
        "\n"
        "# Keep this comment above other_section\n"
        "[other_section]\n"
        "flag = true\n";
    write_bytes(toml, base);

    f.ctx.xo_on_path = true;
    CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::RegisteredCurrent);
    const std::string after_add = read_bytes(toml);
    CHECK(after_add.find("# Keep this comment above other_section") != std::string::npos);
    CHECK(after_add.find("[mcp_servers.godot-xo]") != std::string::npos);

    // Put [mcp_servers.godot-xo] BEFORE the comment and verify update + remove preserve the comment!
    const std::string before_comment =
        "model = \"gpt-5\"\n"
        "\n"
        "[mcp_servers.godot-xo]\n"
        "command = \"/old/xo\"\n"
        "args = [\n"
        "  \"mcp\",\n"
        "]\n"
        "\n"
        "# Keep this comment above other_section\n"
        "[other_section]\n"
        "flag = true\n";
    write_bytes(toml, before_comment);
    auto p = mcp_config::probe(f.ctx, codex, skills::Scope::Project);
    CHECK(p.status == Status::RegisteredForOtherXo);
    CHECK(p.is_managed);

    CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::RegisteredCurrent);
    CHECK(read_bytes(toml).find("# Keep this comment above other_section") != std::string::npos);

    CHECK(unregister_server(f.ctx, codex, skills::Scope::Project).status == Status::NotRegistered);
    const std::string after_rem = read_bytes(toml);
    CHECK(after_rem.find("# Keep this comment above other_section") != std::string::npos);
    CHECK(after_rem.find("[other_section]") != std::string::npos);
    CHECK(after_rem.find("godot-xo") == std::string::npos);

    // Windows backslash path escaping round-trip.
    f.ctx.xo_on_path = false;
    f.ctx.xo_path = fs::path("C:\\Program Files\\xo\\xo.exe");
    const auto win_res = register_server(f.ctx, codex, skills::Scope::Project);
    CHECK(win_res.is_managed);
    const std::string win_toml = read_bytes(toml);
    CHECK(win_toml.find("C:\\\\Program Files\\\\xo\\\\xo.exe") != std::string::npos);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).command == "C:\\Program Files\\xo\\xo.exe");

    // Child subtable [mcp_servers.godot-xo.env] (even empty!) marks entry custom so it is never overwritten or orphaned.
    const std::string with_env_sub =
        "[mcp_servers.godot-xo]\n"
        "command = \"xo\"\n"
        "args = [\"mcp\"]\n"
        "\n"
        "[mcp_servers.godot-xo.env]\n";
    write_bytes(toml, with_env_sub);
    f.ctx.xo_on_path = true;
    auto sub = mcp_config::probe(f.ctx, codex, skills::Scope::Project);
    CHECK(sub.status == Status::RegisteredCustomCurrent);
    CHECK(!sub.is_managed);
    CHECK(unregister_server(f.ctx, codex, skills::Scope::Project).status == Status::RegisteredCustomCurrent);
    CHECK(read_bytes(toml) == with_env_sub);

    // Inline table and dotted key forms -> ParseError, untouched.
    const std::string inline_tbl = "[mcp_servers]\ngodot-xo = { command = \"xo\", args = [\"mcp\"] }\n";
    write_bytes(toml, inline_tbl);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);
    CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);
    CHECK(read_bytes(toml) == inline_tbl);

    const std::string dotted = "mcp_servers.godot-xo.command = \"xo\"\n";
    write_bytes(toml, dotted);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);

    // CODEX_HOME override.
    TempDir codex_home("xo-codex-");
    f.ctx.codex_home = codex_home.path;
    CHECK(register_server(f.ctx, codex, skills::Scope::Global).config_path == codex_home.path / "config.toml");
}

TEST_CASE("mcp config manual probeable (Copilot, Hermes) and unprobeable (Cline) agents") {
    McpFixture f;
    f.ctx.xo_on_path = true;
    const auto &copilot = f.agent("copilot");
    const auto &hermes = f.agent("hermes");
    const auto &cline = f.agent("cline");

    // Copilot: project .vscode/mcp.json (servers.*) and global ~/.copilot/mcp-config.json (mcpServers.*).
    CHECK(mcp_config::probe(f.ctx, copilot, skills::Scope::Project).status == Status::ManualSetup);
    CHECK_THROWS_AS(register_server(f.ctx, copilot, skills::Scope::Project), McpConfigError);

    write_bytes(*f.ctx.project_root / ".vscode" / "mcp.json",
                R"({"servers": {"godot-xo": {"type": "stdio", "command": "xo", "args": ["mcp"]}}})");
    CHECK(mcp_config::probe(f.ctx, copilot, skills::Scope::Project).status == Status::ManualRegisteredCurrent);

    write_bytes(*f.ctx.project_root / ".vscode" / "mcp.json",
                R"({"servers": {"godot-xo": {"type": "stdio", "command": "/other/xo", "args": ["mcp"]}}})");
    CHECK(mcp_config::probe(f.ctx, copilot, skills::Scope::Project).status == Status::ManualRegisteredForOtherXo);

    // Copilot global honors COPILOT_HOME and ignores XDG_CONFIG_HOME.
    TempDir xdg("xo-xdg-"), cop_home("xo-cop-");
    f.ctx.xdg_config_home = xdg.path;
    write_bytes(f.ctx.home / ".copilot" / "mcp-config.json",
                R"({"mcpServers": {"godot-xo": {"command": "xo", "args": ["mcp"]}}})");
    CHECK(mcp_config::probe(f.ctx, copilot, skills::Scope::Global).status == Status::ManualRegisteredCurrent);

    f.ctx.copilot_home = cop_home.path;
    CHECK(mcp_config::probe(f.ctx, copilot, skills::Scope::Global).status == Status::ManualSetup);
    write_bytes(cop_home.path / "mcp-config.json",
                R"({"mcpServers": {"godot-xo": {"command": "xo", "args": ["mcp"]}}})");
    CHECK(mcp_config::probe(f.ctx, copilot, skills::Scope::Global).status == Status::ManualRegisteredCurrent);

    // Hermes: global_only_mcp (~/.hermes/config.yaml, HERMES_HOME override).
    TempDir hermes_home("xo-hermes-");
    f.ctx.hermes_home = hermes_home.path;
    CHECK(mcp_config::probe(f.ctx, hermes, skills::Scope::Project).status == Status::ManualSetup);

    // Block args + deeper nested tools.enabled: false must NOT mark server disabled!
    write_bytes(hermes_home.path / "config.yaml",
                "mcp_servers:\n"
                "  other:\n"
                "    godot-xo:\n"
                "      command: /wrong/xo\n"
                "  godot-xo:\n"
                "    command: xo\n"
                "    args:\n"
                "      - mcp\n"
                "    tools:\n"
                "      enabled: false\n");
    CHECK(mcp_config::probe(f.ctx, hermes, skills::Scope::Project).status == Status::ManualRegisteredCurrent);
    CHECK(mcp_config::probe(f.ctx, hermes, skills::Scope::Global).status == Status::ManualRegisteredCurrent);

    // Top-level enabled: false disables server -> ManualSetup.
    write_bytes(hermes_home.path / "config.yaml",
                "mcp_servers:\n"
                "  godot-xo:\n"
                "    command: \"xo\"\n"
                "    args: [mcp]\n"
                "    enabled: false\n");
    CHECK(mcp_config::probe(f.ctx, hermes, skills::Scope::Global).status == Status::ManualSetup);

    // Cline: unprobeable, global-keyed manual_managed_key.
    auto cl = mcp_config::probe(f.ctx, cline, skills::Scope::Project);
    CHECK(cl.status == Status::ManualSetup);
    CHECK(cl.config_path.empty());
    CHECK(manual_managed_key(f.ctx, cline, skills::Scope::Project) == "cline:global");
    CHECK(manual_managed_key(f.ctx, cline, skills::Scope::Global) == "cline:global");
    CHECK(manual_managed_key(f.ctx, copilot, skills::Scope::Project) !=
          manual_managed_key(f.ctx, copilot, skills::Scope::Global));
}

TEST_CASE("mcp config env override roots and symlink safety") {
    McpFixture f;
    f.ctx.xo_on_path = true;
    const auto &claude = f.agent("claude");
    const auto &pi = f.agent("pi");

    // CLAUDE_CONFIG_DIR and PI_CODING_AGENT_DIR outside $HOME are explicitly allowed write roots.
    TempDir claude_cfg("xo-claude-cfg-"), pi_cfg("xo-pi-cfg-");
    f.ctx.claude_config_dir = claude_cfg.path;
    f.ctx.pi_agent_dir = pi_cfg.path;
    CHECK(register_server(f.ctx, claude, skills::Scope::Global).config_path == claude_cfg.path / ".claude.json");
    CHECK(register_server(f.ctx, pi, skills::Scope::Global).config_path == pi_cfg.path / "mcp.json");

#ifndef _WIN32
    // Symlink inside allowed root -> target updated and symlink preserved!
    const fs::path target_in = f.ctx.home / "real-claude.json";
    write_bytes(target_in, "{}\n");
    f.ctx.claude_config_dir.reset();
    const fs::path link_in = f.ctx.home / ".claude.json";
    fs::create_symlink(target_in, link_in);

    CHECK(register_server(f.ctx, claude, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(fs::is_symlink(link_in));
    CHECK(read_bytes(target_in).find("godot-xo") != std::string::npos);

    // Symlink escaping allowed roots -> read-only probe succeeds, write throws McpConfigError!
    TempDir outside("xo-outside-");
    const fs::path target_out = outside.path / "external.json";
    const std::string ext_json = R"({"mcpServers": {"godot-xo": {"command": "/other/xo", "args": ["mcp"]}}})";
    write_bytes(target_out, ext_json);
    fs::remove(link_in);
    fs::create_symlink(target_out, link_in);

    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Global).status == Status::RegisteredForOtherXo);
    CHECK_THROWS_AS(register_server(f.ctx, claude, skills::Scope::Global), McpConfigError);
    CHECK(read_bytes(target_out) == ext_json);
#endif
}

TEST_CASE("mcp config setup_guidance covers every client and Other (.mcp.json)") {
    McpFixture f;
    f.ctx.xo_on_path = false;
    f.ctx.bundled_cli = true;

    const auto other = setup_guidance(f.ctx, nullptr, skills::Scope::Project);
    CHECK(other.client_id == "other");
    CHECK(other.display_path == ".mcp.json");
    CHECK(other.snippet_format == "json");
    CHECK(other.project_trust_note);
    CHECK(other.platform_specific_path_note);
    CHECK(!other.local_path_note);
    CHECK(json::parse(other.snippet)["mcpServers"][kServerName]["command"] == current_host_bundled_command());

    for (const auto &ag : skills::agents()) {
        const auto gp = setup_guidance(f.ctx, &ag, skills::Scope::Project);
        CHECK(gp.client_id == ag.id);
        if (skills::mcp_scope_requires_global(ag, skills::Scope::Project)) {
            CHECK(!gp.unavailable_reason.empty());
            CHECK(gp.snippet.empty());
            CHECK(!gp.display_path.empty());
        } else {
            CHECK(gp.unavailable_reason.empty());
            CHECK(!gp.snippet.empty());
            CHECK(!gp.display_path.empty());
            if (gp.snippet_format == "json") {
                CHECK_NOTHROW((void)json::parse(gp.snippet));
            }
        }

        const auto g = setup_guidance(f.ctx, &ag, skills::Scope::Global);
        CHECK(g.client_id == ag.id);
        CHECK(!g.display_path.empty());
        if (!ag.global_mcp_path) {
            CHECK(!g.unavailable_reason.empty());
            CHECK(g.snippet.empty());
            CHECK(!g.project_trust_note);
        } else {
            CHECK(g.unavailable_reason.empty());
            CHECK(!g.snippet.empty());
            if (g.snippet_format == "json") {
                CHECK_NOTHROW((void)json::parse(g.snippet));
            }
        }
    }

    const auto claude_g = setup_guidance(f.ctx, &f.agent("claude"), skills::Scope::Project);
    CHECK(claude_g.cli_command.find("claude mcp add --scope project godot-xo -- ") == 0);
    const auto pi_g = setup_guidance(f.ctx, &f.agent("pi"), skills::Scope::Project);
    CHECK(pi_g.cli_command.find("pi mcp add -l godot-xo -- ") == 0);
}

TEST_CASE("mcp config review regressions: data loss, security, damaged configs, and edge cases") {
    McpFixture f;
    f.ctx.xo_on_path = true;
    const auto &claude = f.agent("claude");
    const auto &codex = f.agent("codex");
    const auto &oc = f.agent("opencode");
    const auto &hermes = f.agent("hermes");
    const auto &cursor = f.agent("cursor");
    const auto &copilot = f.agent("copilot");
    const fs::path mcp_json = *f.ctx.project_root / ".mcp.json";

    // Regression 1: Unterminated /* block comment must be ParseError (NEVER treated as empty!).
    const std::string unclosed_leading = "/* unterminated comment\n{\"mcpServers\": {\"keep\": {\"command\": \"x\"}}}\n";
    write_bytes(mcp_json, unclosed_leading);
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::ParseError);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::ParseError);
    CHECK(read_bytes(mcp_json) == unclosed_leading);

    const std::string unclosed_trailing = "{\"mcpServers\": {}} /* unterminated";
    write_bytes(mcp_json, unclosed_trailing);
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::ParseError);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::ParseError);
    CHECK(read_bytes(mcp_json) == unclosed_trailing);
    fs::remove(mcp_json);

    // Regression 2: Unreadable path (directory or unreadable file) must be ProbeError, never treated as empty.
    fs::create_directories(mcp_json);
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::ProbeError);
    CHECK_THROWS_AS(register_server(f.ctx, claude, skills::Scope::Project), McpConfigError);
    fs::remove(mcp_json);
#ifndef _WIN32
    if (::geteuid() != 0) {
        write_bytes(mcp_json, "{\"mcpServers\": {\"keep\": {\"command\": \"x\"}}}\n");
        ::chmod(mcp_json.c_str(), 0000);
        CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::ProbeError);
        CHECK_THROWS_AS(register_server(f.ctx, claude, skills::Scope::Project), McpConfigError);
        ::chmod(mcp_json.c_str(), 0600);
        CHECK(read_bytes(mcp_json).find("\"keep\"") != std::string::npos);
        fs::remove(mcp_json);
    }
#endif

    // Regression 3: Concurrent external agent write is detected and merged instead of clobbered.
    const fs::path claude_global = f.ctx.home / ".claude.json";
    write_bytes(claude_global, "{\"numStartups\": 1, \"mcpServers\": {}}\n");
    struct HookReset {
        ~HookReset() { detail::set_before_replace_hook(nullptr); }
    };
    {
        HookReset reset;
        int fires = 0;
        detail::set_before_replace_hook([&](const fs::path &target) {
            if (fires++ == 0) {
                write_bytes(target,
                            "{\"numStartups\": 99, \"mcpServers\": {\"agent_added\": {\"command\": \"node\"}}}\n");
            }
        });
        auto res = register_server(f.ctx, claude, skills::Scope::Global);
        CHECK(res.status == Status::RegisteredCurrent);
        CHECK(fires >= 2);
        const json merged = json::parse(read_bytes(claude_global));
        CHECK(merged["numStartups"] == 99);
        CHECK(merged["mcpServers"].contains("agent_added"));
        CHECK(merged["mcpServers"].contains(kServerName));
    }
    {
        // Continuous concurrent writes must abort with McpConfigError and keep external agent's latest data.
        HookReset reset;
        int n = 0;
        write_bytes(claude_global, "{\"numStartups\": 10}\n");
        detail::set_before_replace_hook([&](const fs::path &target) {
            ++n;
            write_bytes(target, "{\"numStartups\": " + std::to_string(100 + n) + "}\n");
        });
        CHECK_THROWS_AS(register_server(f.ctx, claude, skills::Scope::Global), McpConfigError);
        const json latest = json::parse(read_bytes(claude_global));
        CHECK(latest["numStartups"] == 100 + n);
    }

    // Regression 4: Comments inside empty/single-member objects (e.g. commented-out servers) survive register & unregister.
    const std::string commented_empty =
        "{\n"
        "  \"mcpServers\": {\n"
        "    // \"disabled-server\": { \"command\": \"foo\", \"args\": [] }\n"
        "  }\n"
        "}\n";
    write_bytes(mcp_json, commented_empty);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCurrent);
    const std::string after_reg_comment = read_bytes(mcp_json);
    CHECK(after_reg_comment.find("// \"disabled-server\"") != std::string::npos);
    CHECK(after_reg_comment.find("\"godot-xo\"") != std::string::npos);

    CHECK(unregister_server(f.ctx, claude, skills::Scope::Project).status == Status::NotRegistered);
    const std::string after_unreg_comment = read_bytes(mcp_json);
    CHECK(after_unreg_comment.find("// \"disabled-server\"") != std::string::npos);
    CHECK(after_unreg_comment.find("\"godot-xo\"") == std::string::npos);

    // Same-line block comment after removed member also survives.
    write_bytes(mcp_json,
                "{\n  \"mcpServers\": {\n    \"godot-xo\": {\"command\": \"xo\", \"args\": [\"mcp\"]} /* keep me */\n  }\n}\n");
    CHECK(unregister_server(f.ctx, claude, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(read_bytes(mcp_json).find("/* keep me */") != std::string::npos);
    fs::remove(mcp_json);

#ifndef _WIN32
    // Regression 5: Temporary file is created with 0600 (never world-readable) for global secrets config.
    {
        HookReset reset;
        fs::remove(claude_global);
        write_bytes(claude_global, "{\"oauthToken\": \"secret\"}\n");
        ::chmod(claude_global.c_str(), 0600);
        bool saw_tmp = false;
        mode_t tmp_mode = 0;
        detail::set_before_replace_hook([&](const fs::path &target) {
            for (const auto &entry : fs::directory_iterator(target.parent_path())) {
                if (entry.path().filename().string().find(".xo-tmp-") != std::string::npos) {
                    struct stat st {};
                    if (::stat(entry.path().c_str(), &st) == 0) {
                        saw_tmp = true;
                        tmp_mode = st.st_mode & 0777;
                    }
                }
            }
        });
        CHECK(register_server(f.ctx, claude, skills::Scope::Global).status == Status::RegisteredCurrent);
        CHECK(saw_tmp);
        CHECK(tmp_mode == 0600);
        struct stat final_st {};
        REQUIRE(::stat(claude_global.c_str(), &final_st) == 0);
        CHECK((final_st.st_mode & 0777) == 0600);
    }
#endif

    // Regression 6: Relative OPENCODE_CONFIG must NEVER disable allowed_write_roots guard.
    {
        skills::Context rel_ctx = f.ctx;
        rel_ctx.opencode_config = fs::path("opencode.json"); // relative path with empty parent_path()!
        const auto roots = skills::allowed_write_roots(rel_ctx);
        for (const auto &r : roots) {
            CHECK(!r.empty());
            CHECK(r.is_absolute());
            CHECK(r != r.root_path());
        }
        CHECK_THROWS_AS(register_server(rel_ctx, oc, skills::Scope::Global), McpConfigError);
#ifndef _WIN32
        // Even with relative OPENCODE_CONFIG set, symlink outside home is still refused for Claude!
        TempDir outside("xo-rel-out-");
        const fs::path ext = outside.path / "secret.json";
        write_bytes(ext, "{}\n");
        fs::remove(claude_global);
        fs::create_symlink(ext, claude_global);
        CHECK_THROWS_AS(register_server(rel_ctx, claude, skills::Scope::Global), McpConfigError);
        fs::remove(claude_global);
#endif
    }

    // Regression 7: Codex TOML with inline `mcp_servers = { ... }` or `[[mcp_servers]]` -> ParseError, untouched.
    const fs::path codex_toml = *f.ctx.project_root / ".codex" / "config.toml";
    const std::string inline_root = "mcp_servers = { other = { command = \"npx\", args = [] } }\n";
    write_bytes(codex_toml, inline_root);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);
    CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);
    CHECK(read_bytes(codex_toml) == inline_root);

    const std::string arr_tbl = "[[mcp_servers]]\nname = \"foo\"\n";
    write_bytes(codex_toml, arr_tbl);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);
    CHECK(read_bytes(codex_toml) == arr_tbl);

    // Regression 8: Legacy OpenCode v1 layout with other servers under `mcp` gets `mcp.godot-xo` (NOT `mcp.servers`).
    const fs::path oc_proj = *f.ctx.project_root / "opencode.json";
    write_bytes(oc_proj,
                "{\n"
                "  \"mcp\": {\n"
                "    \"filesystem\": {\n"
                "      \"type\": \"local\",\n"
                "      \"command\": [\"npx\", \"fs-server\"]\n"
                "    }\n"
                "  }\n"
                "}\n");
    CHECK(register_server(f.ctx, oc, skills::Scope::Project).status == Status::RegisteredCurrent);
    const json oc_v1 = json::parse(read_bytes(oc_proj));
    CHECK(oc_v1["mcp"].contains("filesystem"));
    CHECK(oc_v1["mcp"].contains(kServerName));
    CHECK(!oc_v1["mcp"].contains("servers"));

    // Regression 9: Valid Codex TOML with multi-line basic & literal strings probes and edits cleanly.
    const std::string ml_toml =
        "model = \"gpt-5\"\n"
        "developer_instructions = \"\"\"\n"
        "Line 1 # not a comment\n"
        "Line 2 with \"quotes\"\n"
        "\"\"\" # trailing comment\n"
        "literal_block = '''\n"
        "raw line without equals sign\n"
        "'''\n";
    write_bytes(codex_toml, ml_toml);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::RegisteredCurrent);
    const std::string ml_after = read_bytes(codex_toml);
    CHECK(ml_after.find("Line 1 # not a comment") != std::string::npos);
    CHECK(ml_after.find("raw line without equals sign") != std::string::npos);
    CHECK(ml_after.find("[mcp_servers.godot-xo]") != std::string::npos);

    // Regression 10: setup_guidance shows the right fallback file when no project is open or scope is unavailable.
    {
        skills::Context no_proj = f.ctx;
        no_proj.project_root.reset();
        CHECK(setup_guidance(no_proj, &codex, skills::Scope::Project).display_path == ".codex/config.toml");
        CHECK(setup_guidance(no_proj, &copilot, skills::Scope::Project).display_path == ".vscode/mcp.json");
        CHECK(setup_guidance(no_proj, &cursor, skills::Scope::Project).display_path == ".cursor/mcp.json");
        CHECK(setup_guidance(no_proj, &cursor, skills::Scope::Global).display_path ==
              "(project scope only: .cursor/mcp.json)");
    }

    // Regression 11: Renamed/non-"xo" executable filename (e.g. xo-dev) is managed and removable.
    {
        skills::Context dev_ctx = f.ctx;
        dev_ctx.xo_on_path = false;
#ifdef _WIN32
        dev_ctx.xo_path = f.tmp.path / "bin" / "xo-dev.exe";
#else
        dev_ctx.xo_path = f.tmp.path / "bin" / "xo-dev";
#endif
        write_bytes(dev_ctx.xo_path, "stub");
        fs::remove(mcp_json);
        auto r = register_server(dev_ctx, claude, skills::Scope::Project);
        CHECK(r.status == Status::RegisteredCurrent);
        CHECK(r.is_managed);
        CHECK(unregister_server(dev_ctx, claude, skills::Scope::Project).status == Status::NotRegistered);

        fs::remove(codex_toml);
        auto rc = register_server(dev_ctx, codex, skills::Scope::Project);
        CHECK(rc.status == Status::RegisteredCurrent);
        CHECK(rc.is_managed);
        CHECK(unregister_server(dev_ctx, codex, skills::Scope::Project).status == Status::NotRegistered);
    }

    // Regression 12: Concurrent registration threads on the same config file succeed cleanly (tests Windows lock too!).
    {
        fs::remove(mcp_json);
        std::vector<std::thread> threads;
        std::atomic<int> failures{0};
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&]() {
                try {
                    auto r = register_server(f.ctx, claude, skills::Scope::Project);
                    if (r.status != Status::RegisteredCurrent)
                        ++failures;
                } catch (...) {
                    ++failures;
                }
            });
        }
        for (auto &th : threads)
            th.join();
        CHECK(failures == 0);
        CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCurrent);
    }

    // Regression 13: OpenCode unregister removes BOTH managed v2 `mcp.servers.godot-xo` and managed legacy `mcp.godot-xo`.
    write_bytes(oc_proj,
                "{\n"
                "  \"mcp\": {\n"
                "    \"servers\": {\n"
                "      \"godot-xo\": {\"type\": \"local\", \"command\": [\"xo\", \"mcp\"]}\n"
                "    },\n"
                "    \"godot-xo\": {\"type\": \"local\", \"command\": [\"xo\", \"mcp\"]}\n"
                "  }\n"
                "}\n");
    CHECK(unregister_server(f.ctx, oc, skills::Scope::Project).status == Status::NotRegistered);
    const json oc_clean = json::parse(read_bytes(oc_proj));
    CHECK(!oc_clean["mcp"]["servers"].contains(kServerName));
    CHECK(!oc_clean["mcp"].contains(kServerName));

    // Regression 14: Hermes YAML with inline comments after `args:` and after `args: ["mcp"]` probes as registered.
    TempDir hermes_dir("xo-hermes-c-");
    f.ctx.hermes_home = hermes_dir.path;
    write_bytes(hermes_dir.path / "config.yaml",
                "mcp_servers:\n"
                "  godot-xo:\n"
                "    command: xo # binary\n"
                "    args: # pass mcp\n"
                "      - mcp # subcommand\n");
    CHECK(mcp_config::probe(f.ctx, hermes, skills::Scope::Global).status == Status::ManualRegisteredCurrent);

    write_bytes(hermes_dir.path / "config.yaml",
                "mcp_servers:\n"
                "  godot-xo:\n"
                "    command: xo\n"
                "    args: [\"mcp\"] # inline comment\n");
    CHECK(mcp_config::probe(f.ctx, hermes, skills::Scope::Global).status == Status::ManualRegisteredCurrent);

    // Follow-up 1 (Fix 4): Comment-only file preserves all comments on register.
    const std::string comment_only = "// \"github\": { \"command\": \"npx\", \"args\": [\"-y\", \"github\"] }\n/* note */\n";
    write_bytes(mcp_json, comment_only);
    CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCurrent);
    const std::string after_comment_only = read_bytes(mcp_json);
    CHECK(after_comment_only.find("// \"github\":") != std::string::npos);
    CHECK(after_comment_only.find("/* note */") != std::string::npos);
    CHECK(after_comment_only.find("\"godot-xo\"") != std::string::npos);

    // Follow-up 2 (Fix 3): Registering when already RegisteredCurrent with identical command skips rewriting disk.
    {
        HookReset reset;
        int replace_calls = 0;
        detail::set_before_replace_hook([&](const fs::path &) { ++replace_calls; });
        CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCurrent);
        CHECK(replace_calls == 0);
    }

    // Follow-up 3 (Fix 11): Upgrading from xo-1.3 to xo-1.4 updates in place; xo-wrapper.sh stays custom.
    {
        skills::Context v13 = f.ctx;
        v13.xo_on_path = false;
#ifdef _WIN32
        v13.xo_path = f.tmp.path / "bin" / "xo-1.3.exe";
#else
        v13.xo_path = f.tmp.path / "bin" / "xo-1.3";
#endif
        write_bytes(v13.xo_path, "stub13");
        fs::remove(mcp_json);
        CHECK(register_server(v13, claude, skills::Scope::Project).status == Status::RegisteredCurrent);

        skills::Context v14 = v13;
#ifdef _WIN32
        v14.xo_path = f.tmp.path / "bin" / "xo-1.4.exe";
#else
        v14.xo_path = f.tmp.path / "bin" / "xo-1.4";
#endif
        write_bytes(v14.xo_path, "stub14");
        auto probed = mcp_config::probe(v14, claude, skills::Scope::Project);
        CHECK(probed.status == Status::RegisteredForOtherXo);
        CHECK(probed.is_managed);
        auto upgraded = register_server(v14, claude, skills::Scope::Project);
        CHECK(upgraded.status == Status::RegisteredCurrent);
        CHECK(upgraded.command == path_string(v14.xo_path));

        // Wrapper scripts (e.g. xo-wrapper.sh) are NOT treated as managed xo binaries.
        const std::string wrapper_json =
            "{\n  \"mcpServers\": {\n    \"godot-xo\": {\"command\": \"/usr/local/bin/xo-wrapper.sh\", \"args\": [\"mcp\"]}\n  }\n}\n";
        write_bytes(mcp_json, wrapper_json);
        auto wp = mcp_config::probe(v14, claude, skills::Scope::Project);
        CHECK(wp.status == Status::RegisteredCustomCurrent);
        CHECK(!wp.is_managed);
        CHECK(register_server(v14, claude, skills::Scope::Project).status == Status::RegisteredCustomCurrent);
        CHECK(read_bytes(mcp_json) == wrapper_json);
    }

    // Follow-up 4 (Fix 8): OpenCode `mcp` with only non-server settings (e.g. timeout) uses v2 `mcp.servers`.
    write_bytes(oc_proj, "{\n  \"mcp\": {\n    \"timeout\": 5000\n  }\n}\n");
    CHECK(register_server(f.ctx, oc, skills::Scope::Project).status == Status::RegisteredCurrent);
    const json oc_timeout = json::parse(read_bytes(oc_proj));
    CHECK(oc_timeout["mcp"]["timeout"] == 5000);
    CHECK(oc_timeout["mcp"]["servers"].contains(kServerName));
    CHECK(!oc_timeout["mcp"].contains(kServerName));

    // Follow-up 5 (Fix 9): Codex TOML with multi-line array inside an inline table parses and edits cleanly,
    // while multi-line `mcp_servers = { ... }` is still rejected as ParseError.
    const std::string ml_inline_tbl =
        "[profiles.dev]\n"
        "opts = { items = [\n"
        "  \"a\",\n"
        "  \"b\"\n"
        "] }\n";
    write_bytes(codex_toml, ml_inline_tbl);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::NotRegistered);
    CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::RegisteredCurrent);
    CHECK(read_bytes(codex_toml).find("[profiles.dev]") != std::string::npos);
    CHECK(read_bytes(codex_toml).find("[mcp_servers.godot-xo]") != std::string::npos);

    const std::string ml_inline_mcp = "mcp_servers = {\n  other = { command = \"npx\", args = [] }\n}\n";
    write_bytes(codex_toml, ml_inline_mcp);
    CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);
    CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::ParseError);
    CHECK(read_bytes(codex_toml) == ml_inline_mcp);

    // Phase 4 review item 2: compiled custom wrapper `/usr/local/bin/xo-sandbox` is custom (NEVER overwritten/deleted!).
    {
        const std::string sandbox_json =
            "{\n  \"mcpServers\": {\n    \"godot-xo\": {\"command\": \"/usr/local/bin/xo-sandbox\", \"args\": [\"mcp\"]}\n  }\n}\n";
        write_bytes(mcp_json, sandbox_json);
        auto sp = mcp_config::probe(f.ctx, claude, skills::Scope::Project);
        CHECK(sp.status == Status::RegisteredCustomCurrent);
        CHECK(!sp.is_managed);
        CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCustomCurrent);
        CHECK(read_bytes(mcp_json) == sandbox_json);
        CHECK(unregister_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCustomCurrent);
        CHECK(read_bytes(mcp_json) == sandbox_json);
    }

    // Phase 4 review item 3: global entry pointing to Project A's still-executable bundled xo
    // stays RegisteredCurrent when probed/registered from Project B's bundled xo (no flip-flopping!).
    {
        TempDir projA("xo-projA-"), projB("xo-projB-");
        write_bytes(projA.path / "addons" / "xo" / "xo.gdextension", "");
        write_bytes(projB.path / "addons" / "xo" / "xo.gdextension", "");
        const fs::path binA = projA.path / current_host_bundled_command();
        const fs::path binB = projB.path / current_host_bundled_command();
        write_bytes(binA, "#!/bin/sh\n");
        write_bytes(binB, "#!/bin/sh\n");
#ifndef _WIN32
        ::chmod(binA.c_str(), 0755);
        ::chmod(binB.c_str(), 0755);
#endif
        skills::Context ctxA = f.ctx;
        ctxA.xo_on_path = false;
        ctxA.bundled_cli = true;
        ctxA.project_root = projA.path;
        ctxA.xo_path = binA;

        skills::Context ctxB = f.ctx;
        ctxB.xo_on_path = false;
        ctxB.bundled_cli = true;
        ctxB.project_root = projB.path;
        ctxB.xo_path = binB;

        fs::remove(claude_global);
        CHECK(register_server(ctxA, claude, skills::Scope::Global).status == Status::RegisteredCurrent);
        // Project B sees Project A's still-executable global server as RegisteredCurrent and keeps it.
        CHECK(mcp_config::probe(ctxB, claude, skills::Scope::Global).status == Status::RegisteredCurrent);
        CHECK(register_server(ctxB, claude, skills::Scope::Global).command == path_string(binA));

        // Once Project A's binary is deleted, Project B sees RegisteredForOtherXo and updates it to Project B.
        fs::remove(binA);
        CHECK(mcp_config::probe(ctxB, claude, skills::Scope::Global).status == Status::RegisteredForOtherXo);
        auto fixed = register_server(ctxB, claude, skills::Scope::Global);
        CHECK(fixed.status == Status::RegisteredCurrent);
        CHECK(fixed.command == path_string(binB));
    }

    // Phase 4 review item 5: lone UTF-16 surrogates (e.g. \ud83d) in ~/.claude.json do not cause ParseError!
    {
        const std::string with_surrogate =
            "{\n"
            "  \"history\": [\"lone high \\ud83d here\", \"lone low \\udc00 here\", \"pair \\ud83d\\ude00 ok\"],\n"
            "  \"mcpServers\": {}\n"
            "}\n";
        write_bytes(claude_global, with_surrogate);
        CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Global).status == Status::NotRegistered);
        CHECK(register_server(f.ctx, claude, skills::Scope::Global).status == Status::RegisteredCurrent);
        const std::string after_surr = read_bytes(claude_global);
        CHECK(after_surr.find("\\ud83d") != std::string::npos);
        CHECK(after_surr.find("\"godot-xo\"") != std::string::npos);
    }

    // Phase 4 review item 6: large deeply-nested ~/.claude.json parses and edits in O(N) without blowing up.
    {
        std::string large = "{\n  \"projects\": {\n";
        for (int p = 0; p < 50; ++p) {
            if (p > 0)
                large += ",\n";
            large += "    \"/p/" + std::to_string(p) + "\": ";
            for (int d = 0; d < 40; ++d)
                large += "{\"k\":";
            large += "\"" + std::string(200, 'x') + "\"";
            for (int d = 0; d < 40; ++d)
                large += "}";
        }
        large += "\n  },\n  \"mcpServers\": {}\n}\n";
        write_bytes(claude_global, large);
        CHECK(mcp_config::probe(f.ctx, claude, skills::Scope::Global).status == Status::NotRegistered);
        CHECK(register_server(f.ctx, claude, skills::Scope::Global).status == Status::RegisteredCurrent);
    }

    // Hermes YAML 1.1 false values (`no` and `off`) disable server.
    for (const char *falsy : {"no", "No", "off", "OFF"}) {
        write_bytes(hermes_dir.path / "config.yaml",
                    std::string("mcp_servers:\n  godot-xo:\n    command: xo\n    args: [mcp]\n    enabled: ") +
                        falsy + "\n");
        CHECK(mcp_config::probe(f.ctx, hermes, skills::Scope::Global).status == Status::ManualSetup);
    }

    // Post-Phase-5 Major #4: TOML quoted keys containing '=' (e.g. "a=b" = 1) must not fail probe/edit.
    {
        const std::string quoted_key_toml =
            "\"a=b\" = 1\n"
            "'c=d' = \"val\"\n"
            "nested.\"e\\\"=f\" = true\n"
            "[profiles.dev]\n"
            "\"k=v\" = [\"x\", \"y\"]\n";
        write_bytes(codex_toml, quoted_key_toml);
        CHECK(mcp_config::probe(f.ctx, codex, skills::Scope::Project).status == Status::NotRegistered);
        CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::RegisteredCurrent);
        const std::string after = read_bytes(codex_toml);
        CHECK(after.find("\"a=b\" = 1\n") != std::string::npos);
        CHECK(after.find("'c=d' = \"val\"\n") != std::string::npos);
        CHECK(after.find("nested.\"e\\\"=f\" = true\n") != std::string::npos);
        CHECK(after.find("[mcp_servers.godot-xo]") != std::string::npos);
    }

    // Post-Phase-5 Minor: mixed LF/CRLF files preserve each untouched line's original line ending.
    {
        const std::string mixed_json =
            "{\r\n"
            "  \"mcpServers\": {\n"
            "    \"other\": {\"command\": \"npx\", \"args\": [\"-y\", \"pkg\"]}\n"
            "  }\n"
            "}\n";
        write_bytes(mcp_json, mixed_json);
        CHECK(register_server(f.ctx, claude, skills::Scope::Project).status == Status::RegisteredCurrent);
        const std::string after_add = read_bytes(mcp_json);
        CHECK(after_add.rfind("{\r\n", 0) == 0);
        CHECK(after_add.find("  \"mcpServers\": {\n") != std::string::npos);
        CHECK(after_add.find("  \"mcpServers\": {\r\n") == std::string::npos);
        CHECK(unregister_server(f.ctx, claude, skills::Scope::Project).status == Status::NotRegistered);
        const std::string after_rm = read_bytes(mcp_json);
        CHECK(after_rm == mixed_json);

        const std::string mixed_toml =
            "model = \"gpt-5\"\r\n"
            "approval = \"never\"\n"
            "[profiles.dev]\n"
            "model = \"gpt-5-mini\"\n";
        write_bytes(codex_toml, mixed_toml);
        CHECK(register_server(f.ctx, codex, skills::Scope::Project).status == Status::RegisteredCurrent);
        const std::string toml_add = read_bytes(codex_toml);
        CHECK(toml_add.rfind("model = \"gpt-5\"\r\n", 0) == 0);
        CHECK(toml_add.find("approval = \"never\"\n") != std::string::npos);
        CHECK(toml_add.find("approval = \"never\"\r\n") == std::string::npos);
        CHECK(unregister_server(f.ctx, codex, skills::Scope::Project).status == Status::NotRegistered);
        CHECK(read_bytes(codex_toml) == mixed_toml);
    }

#ifndef _WIN32
    // Post-Phase-5 Minor: brand-new project config files honor the process umask instead of forcing 0644.
    {
        std::error_code ec;
        fs::remove(mcp_json, ec);
        const mode_t old_mask = ::umask(0077);
        const auto reg = register_server(f.ctx, claude, skills::Scope::Project);
        ::umask(old_mask);
        CHECK(reg.status == Status::RegisteredCurrent);
        struct stat st {};
        REQUIRE(::stat(mcp_json.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == 0600);
    }
#endif

    // Post-Phase-5 Minor: setup_guidance for Cursor in global scope explicitly notes project-scope-only,
    // clears project_trust_note, and omits snippet/CLI command.
    {
        const auto *cursor_agent = skills::find_agent("cursor");
        REQUIRE(cursor_agent != nullptr);
        const auto g = setup_guidance(f.ctx, cursor_agent, skills::Scope::Global);
        CHECK(g.display_path.find("project scope only") != std::string::npos);
        CHECK(g.display_path.find(".cursor/mcp.json") != std::string::npos);
        CHECK(!g.unavailable_reason.empty());
        CHECK(!g.project_trust_note);
        CHECK(g.snippet.empty());
        CHECK(g.cli_command.empty());
    }
}

TEST_CASE("mcp config DSH inserts one mcp-client row into the home cordis.patch.yml") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";

    // DSH has no project-scoped MCP target: a project install must not touch
    // the machine-wide file.
    const auto project_probe = mcp_config::probe(f.ctx, dsh, skills::Scope::Project);
    CHECK(project_probe.status == Status::ScopeUnavailable);
    CHECK(project_probe.config_path.empty());
    CHECK(project_probe.display_path.find("cordis.patch.yml") != std::string::npos);
    CHECK_THROWS_AS(register_server(f.ctx, dsh, skills::Scope::Project), McpConfigError);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);

    const auto reg = register_server(f.ctx, dsh, skills::Scope::Global);
    CHECK(reg.status == Status::RegisteredCurrent);
    CHECK(reg.is_managed);
    CHECK(reg.command == path_string(f.ctx.xo_path));
    CHECK(reg.config_path == patch);
    REQUIRE(fs::exists(patch));
    const std::string text = read_bytes(patch);
    CHECK(text.find("- insert:") != std::string::npos);
    CHECK(text.find("- id: mcp-godot-xo") != std::string::npos);
    CHECK(text.find("name: '@deepseek-ai/dsh-mcp-client'") != std::string::npos);
    CHECK(text.find("serverName: godot-xo") != std::string::npos);
    CHECK(text.find("transport: stdio") != std::string::npos);
    CHECK(text.find("args:\n          - mcp") != std::string::npos);

    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    const std::string before = text;
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(read_bytes(patch) == before);

    const auto removed = unregister_server(f.ctx, dsh, skills::Scope::Global);
    CHECK(removed.status == Status::NotRegistered);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Project).status == Status::ScopeUnavailable);
    // xo created the file and nothing else was in it: removal deletes it.
    CHECK(!fs::exists(patch));
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
}

TEST_CASE("mcp config DSH keeps comments and sibling patches and updates only its own row") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";

    const std::string original =
        "# machine-local preferences\n"
        "- insert:\n"
        "    - id: other-server\n"
        "      name: '@deepseek-ai/dsh-mcp-client'\n"
        "      config:\n"
        "        serverName: other\n"
        "        transport: stdio\n"
        "        command: 'other-mcp'\n"
        "- id: ui-theme\n"
        "  name: '@deepseek-ai/dsh-client-ui-theme'\n"
        "  config:\n"
        "    fontSize: 18\n";
    write_bytes(patch, original);

    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    const std::string added = read_bytes(patch);
    CHECK(added.rfind("# machine-local preferences\n", 0) == 0);
    CHECK(added.find("- id: other-server") != std::string::npos);
    CHECK(added.find("- id: ui-theme") != std::string::npos);
    CHECK(added.size() > original.size());

    // A different xo executable rewrites only the managed command value.
    fs::path other_xo = f.tmp.path / "other" / "xo";
    write_bytes(other_xo, "stub");
    f.ctx.xo_path = other_xo;
    const auto stale = mcp_config::probe(f.ctx, dsh, skills::Scope::Global);
    CHECK(stale.status == Status::RegisteredForOtherXo);
    const auto updated = register_server(f.ctx, dsh, skills::Scope::Global);
    CHECK(updated.status == Status::RegisteredCurrent);
    CHECK(updated.command == path_string(other_xo));
    const std::string rewritten = read_bytes(patch);
    CHECK(rewritten.find(path_string(other_xo)) != std::string::npos);
    CHECK(rewritten.find("- id: other-server") != std::string::npos);
    CHECK(rewritten.find("fontSize: 18") != std::string::npos);

    // Removing the managed row leaves the original file byte for byte.
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(read_bytes(patch) == original);
}

TEST_CASE("mcp config DSH leaves custom rows and malformed YAML alone") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";

    // A row with the managed id but a user-chosen argument is custom.
    const std::string custom =
        "- insert:\n"
        "    - id: mcp-godot-xo\n"
        "      name: '@deepseek-ai/dsh-mcp-client'\n"
        "      config:\n"
        "        serverName: godot-xo\n"
        "        transport: stdio\n"
        "        command: 'xo'\n"
        "        args: [mcp, --app, godot-1]\n";
    write_bytes(patch, custom);
    const auto p = mcp_config::probe(f.ctx, dsh, skills::Scope::Global);
    CHECK((p.status == Status::RegisteredCustomCurrent || p.status == Status::RegisteredCustomForOtherXo));
    CHECK(!p.is_managed);
    const auto kept = register_server(f.ctx, dsh, skills::Scope::Global);
    CHECK((kept.status == Status::RegisteredCustomCurrent || kept.status == Status::RegisteredCustomForOtherXo));
    CHECK(read_bytes(patch) == custom);

    // A top-level mapping is not a patch list.
    write_bytes(patch, "mcpServers:\n  godot-xo:\n    command: xo\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
    CHECK(read_bytes(patch) == "mcpServers:\n  godot-xo:\n    command: xo\n");

    // Tabs cannot indent YAML.
    write_bytes(patch, "- insert:\n\t- id: mcp-godot-xo\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);

    // The patch list must start at column 0.
    write_bytes(patch, "  - insert:\n      - id: other\n        name: '@x/y'\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);

    // A document end marker would make an appended row a second document.
    const std::string ended =
        "- insert:\n"
        "    - id: other\n"
        "      name: '@x/y'\n"
        "...\n";
    write_bytes(patch, ended);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
    CHECK(read_bytes(patch) == ended);

    // Two managed ids cannot be resolved unambiguously.
    write_bytes(patch,
                "- insert:\n"
                "    - id: mcp-godot-xo\n"
                "      name: '@deepseek-ai/dsh-mcp-client'\n"
                "- insert:\n"
                "    - id: mcp-godot-xo\n"
                "      name: '@deepseek-ai/dsh-mcp-client'\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
}

TEST_CASE("mcp config DSH handles an empty patch file, [], BOM, CRLF, and the \"other xo\" status") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";

    // An explicit empty YAML list is replaced instead of appended after.
    write_bytes(patch, "[]\n");
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(read_bytes(patch).find("[]") == std::string::npos);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(!fs::exists(patch));

    // BOM and CRLF survive, and remove restores the original bytes.
    const std::string original =
        "\xEF\xBB\xBF# comment\r\n"
        "- insert:\r\n"
        "    - id: keep-me\r\n"
        "      name: '@deepseek-ai/dsh-example'\r\n";
    write_bytes(patch, original);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    const std::string added = read_bytes(patch);
    CHECK(added.rfind("\xEF\xBB\xBF# comment\r\n", 0) == 0);
    CHECK(added.find("mcp-godot-xo") != std::string::npos);
    CHECK(added.find("args:\r\n") != std::string::npos);
    CHECK(added.find("\r\n") != std::string::npos);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(read_bytes(patch) == original);

    // A comments-only patch keeps its comments and gains an explicit empty list.
    write_bytes(patch, "# keep this note\n");
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(read_bytes(patch) == "# keep this note\n[]\n");

    // Setup guidance returns a YAML snippet at global scope and explains why a
    // project-scope install cannot edit the machine-wide file.
    const auto g = setup_guidance(f.ctx, &dsh, skills::Scope::Global);
    CHECK(g.client_id == "dsh");
    CHECK(g.snippet_format == "yaml");
    CHECK(g.snippet.find("- insert:") == 0);
    CHECK(g.snippet.find("serverName: godot-xo") != std::string::npos);
    CHECK(g.restart_note);
    CHECK(g.cli_command.empty());
    CHECK(g.display_path.find("cordis.patch.yml") != std::string::npos);

    const auto gp = setup_guidance(f.ctx, &dsh, skills::Scope::Project);
    CHECK(!gp.unavailable_reason.empty());
    CHECK(gp.snippet.empty());
    CHECK(!gp.restart_note);
}

TEST_CASE("mcp config DSH finds id at any key position and only below insert") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const std::string xo = path_string(f.ctx.xo_path);

    // `id` after another key is still our row.
    const std::string id_second =
        "- insert:\n"
        "    - name: '@deepseek-ai/dsh-mcp-client'\n"
        "      id: mcp-godot-xo\n"
        "      config:\n"
        "        serverName: godot-xo\n"
        "        transport: stdio\n"
        "        command: '" + xo + "'\n"
        "        args:\n"
        "          - mcp\n";
    write_bytes(patch, id_second);
    const auto p = mcp_config::probe(f.ctx, dsh, skills::Scope::Global);
    CHECK(p.status == Status::RegisteredCurrent);
    CHECK(p.is_managed);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(read_bytes(patch) == id_second);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(!fs::exists(patch));

    // A top-level patch that targets this id is not an inserted row: leave it
    // alone, and do not delete it on remove.
    const std::string top_level =
        "- id: mcp-godot-xo\n"
        "  name: '@deepseek-ai/dsh-mcp-client'\n"
        "  config:\n"
        "    serverName: godot-xo\n"
        "    transport: stdio\n"
        "    command: 'xo'\n"
        "    args: [mcp]\n";
    write_bytes(patch, top_level);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(read_bytes(patch) == top_level);
}

TEST_CASE("mcp config DSH keeps the command line's trailing comment when updating") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const fs::path other_xo = f.tmp.path / "other" / "xo";
    write_bytes(other_xo, "stub");

    write_bytes(patch,
                "- insert:\n"
                "    - id: mcp-godot-xo\n"
                "      name: '@deepseek-ai/dsh-mcp-client'\n"
                "      config:\n"
                "        serverName: godot-xo\n"
                "        transport: stdio\n"
                "        command: '" + path_string(other_xo) + "'  # keep this\n"
                "        args:\n"
                "          - mcp\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredForOtherXo);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    const std::string text = read_bytes(patch);
    CHECK(text.find("command: '" + path_string(f.ctx.xo_path) + "'  # keep this") != std::string::npos);
}

TEST_CASE("mcp config DSH updates an unquoted command with spaces without corrupting the line") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const fs::path other_xo = f.tmp.path / "other bin" / "xo";
    write_bytes(other_xo, "stub");

    write_bytes(patch,
                "- insert:\n"
                "    - id: mcp-godot-xo\n"
                "      name: '@deepseek-ai/dsh-mcp-client'\n"
                "      config:\n"
                "        serverName: godot-xo\n"
                "        transport: stdio\n"
                "        command: " + path_string(other_xo) + "  # keep this\n"
                "        args:\n"
                "          - mcp\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredForOtherXo);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    const std::string text = read_bytes(patch);
    const std::string expected =
        "        command: '" + path_string(f.ctx.xo_path) + "'  # keep this";
    CHECK(text.find(expected) != std::string::npos);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
}

TEST_CASE("mcp config DSH treats a quoted empty argument as custom") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";

    const std::string custom =
        "- insert:\n"
        "    - id: mcp-godot-xo\n"
        "      name: '@deepseek-ai/dsh-mcp-client'\n"
        "      config:\n"
        "        serverName: godot-xo\n"
        "        transport: stdio\n"
        "        command: '" + path_string(f.ctx.xo_path) + "'\n"
        "        args: [mcp, '']\n";
    write_bytes(patch, custom);
    const auto p = mcp_config::probe(f.ctx, dsh, skills::Scope::Global);
    CHECK(p.status == Status::RegisteredCustomCurrent);
    CHECK(!p.is_managed);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCustomCurrent);
    CHECK(read_bytes(patch) == custom);
}

TEST_CASE("mcp config DSH removes a whole group patch when its insert empties") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const std::string xo = path_string(f.ctx.xo_path);

    // DSH ignores config/disabled while insert is present. Leaving those keys
    // behind after removing the insert would activate them, so the whole item
    // goes.
    const std::string with_config =
        "- id: some-group\n"
        "  config:\n"
        "    - id: child\n"
        "  insert:\n"
        "    - id: mcp-godot-xo\n"
        "      name: '@deepseek-ai/dsh-mcp-client'\n"
        "      config:\n"
        "        serverName: godot-xo\n"
        "        transport: stdio\n"
        "        command: '" + xo + "'\n"
        "        args:\n"
        "          - mcp\n";
    write_bytes(patch, with_config);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(!fs::exists(patch));
}

TEST_CASE("mcp config DSH ignores an insert key nested in plugin config") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const std::string xo = path_string(f.ctx.xo_path);
    const std::string nested =
        "- id: some-plugin\n"
        "  config:\n"
        "    nested:\n"
        "      insert:\n"
        "        - id: mcp-godot-xo\n"
        "          name: '@deepseek-ai/dsh-mcp-client'\n"
        "          config:\n"
        "            serverName: godot-xo\n"
        "            transport: stdio\n"
        "            command: '" + xo + "'\n"
        "            args:\n"
        "              - mcp\n";
    write_bytes(patch, nested);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(read_bytes(patch) == nested);
}

TEST_CASE("mcp config DSH keeps a sibling row in the same insert list") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const std::string xo = path_string(f.ctx.xo_path);
    const std::string both =
        "- insert:\n"
        "    - id: other-server\n"
        "      name: '@deepseek-ai/dsh-mcp-client'\n"
        "      config:\n"
        "        serverName: other\n"
        "        transport: stdio\n"
        "        command: 'other-mcp'\n"
        "    - id: mcp-godot-xo\n"
        "      name: '@deepseek-ai/dsh-mcp-client'\n"
        "      config:\n"
        "        serverName: godot-xo\n"
        "        transport: stdio\n"
        "        command: '" + xo + "'\n"
        "        args:\n"
        "          - mcp\n";
    write_bytes(patch, both);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    const std::string left = read_bytes(patch);
    CHECK(left.find("other-server") != std::string::npos);
    CHECK(left.find("mcp-godot-xo") == std::string::npos);
}

TEST_CASE("mcp config DSH removes an insert wrapper that has a trailing comment") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const std::string xo = path_string(f.ctx.xo_path);

    write_bytes(patch,
                "- insert:  # wrapper note\n"
                "    - id: mcp-godot-xo\n"
                "      name: '@deepseek-ai/dsh-mcp-client'\n"
                "      config:\n"
                "        serverName: godot-xo\n"
                "        transport: stdio\n"
                "        command: '" + xo + "'\n"
                "        args:\n"
                "          - mcp\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(unregister_server(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(!fs::exists(patch));
}

TEST_CASE("mcp config DSH handles commented document markers and block scalars") {
    McpFixture f;
    TempDir dsh_home("xo-dsh-");
    f.ctx.dsh_home = dsh_home.path;
    const auto &dsh = f.agent("dsh");
    const fs::path patch = dsh_home.path / "cordis.patch.yml";
    const std::string xo = path_string(f.ctx.xo_path);

    // A commented document end marker is still a marker.
    const std::string ended =
        "- insert:\n"
        "    - id: other\n"
        "      name: '@x/y'\n"
        "...  # end\n";
    write_bytes(patch, ended);
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::ParseError);
    CHECK(read_bytes(patch) == ended);

    // A `...` line inside a block scalar is content, not a document marker.
    write_bytes(patch,
                "- id: other\n"
                "  config:\n"
                "    text: |\n"
                "      ...\n");
    CHECK(mcp_config::probe(f.ctx, dsh, skills::Scope::Global).status == Status::NotRegistered);
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);

    // A commented document start marker at column 0 is accepted.
    write_bytes(patch,
                "---  # header\n"
                "- insert:\n"
                "    - id: other\n"
                "      name: '@x/y'\n");
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);

    // An empty list with a comment is still the file-level empty list.
    write_bytes(patch, "[]  # empty\n");
    CHECK(register_server(f.ctx, dsh, skills::Scope::Global).status == Status::RegisteredCurrent);
    CHECK(read_bytes(patch).find("[]") == std::string::npos);
}
