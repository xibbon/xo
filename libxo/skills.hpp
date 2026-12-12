// Installs the godot-xo agent skill into the skills folder of coding agents
// (Claude Code, Codex, Cursor and others). A port of Xogot's AITools module
// (AgentCatalog.swift, SkillBundleLoader.swift, SkillInstaller.swift).
// The CLI (`xo skill`) and the editor dialog both use this code.
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace xo::skills {

/// The folder name of our skill, and of the skill that Xogot installs. The
/// two names are different, so one install never replaces the other.
inline constexpr const char *kSkillId = "godot-xo";
inline constexpr const char *kXogotSkillId = "xogot-game-design";
inline constexpr const char *kEntryFile = "SKILL.md";
/// The record that install writes into the skill folder: the xo version, the
/// xo path and a hash of each file. Probe compares the folder with it, so it
/// can tell an old skill from a skill that the user changed.
inline constexpr const char *kManifestFile = ".xo-install.json";

enum class Scope { Project, Global };
enum class Interface { Cli, Mcp };

enum class McpMode {
    Automatic,
    ManualProbeable,
    ManualUnprobeable,
    Unsupported,
};

enum class McpSchema {
    StandardJson,      // mcpServers.godot-xo
    OpenCodeJson,      // mcp.servers.godot-xo (v2) or legacy mcp.godot-xo
    CodexToml,         // [mcp_servers.godot-xo]
    VsCodeServersJson, // servers.godot-xo (type: stdio)
    CopilotCliJson,    // mcpServers.godot-xo (type: local, tools: ["*"])
    HermesYaml,        // mcp_servers.godot-xo (YAML, read-only)
    DshPatchYaml,      // $DSH_HOME/cordis.patch.yml: insert a dsh-mcp-client row
};

struct Agent {
    const char *id;
    const char *name;
    /// The skills folder, relative to the project root.
    const char *project_dir;
    /// The skills folder, relative to the home folder. Null when the agent
    /// has no user-wide skills folder.
    const char *global_dir;
    /// MCP server config integration mode.
    McpMode mcp_mode = McpMode::Unsupported;
    McpSchema project_mcp_schema = McpSchema::StandardJson;
    McpSchema global_mcp_schema = McpSchema::StandardJson;
    /// Relative to project root, or null when MCP config is global/host-only.
    const char *project_mcp_path = nullptr;
    /// Relative to home (or display path hint for host-global unprobeable clients),
    /// or null when project-only (Cursor).
    const char *global_mcp_path = nullptr;
    /// True when the agent only has one global/host MCP config file (Cline, Hermes, DSH).
    bool global_only_mcp = false;
    /// True when only the global scope may create or remove this agent's MCP
    /// entry. A project-scope install then installs the skill and leaves the
    /// machine-wide MCP configuration alone (DeepSeek Harness).
    bool mcp_write_global_only = false;
};

/// True when a project-scope MCP change would write a machine-wide file, so
/// the caller must leave the MCP configuration untouched for this scope.
inline bool mcp_scope_requires_global(const Agent &agent, Scope scope) {
    return agent.mcp_write_global_only && scope == Scope::Project;
}

/// Every agent we can install for, in display order.
const std::vector<Agent> &agents();
const Agent *find_agent(const std::string &id);

const char *scope_name(Scope scope);
std::optional<Scope> parse_scope(const std::string &name);

const char *interface_name(Interface iface);
std::optional<Interface> parse_interface(const std::string &name);

class SkillError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

/// Relative path (with '/' separators) to file bytes.
using FileMap = std::map<std::string, std::string>;

/// Reads every regular file under dir. Hidden files and folders (names that
/// start with '.') are skipped, so a .DS_Store does not count as a change.
FileMap read_tree(const std::filesystem::path &dir);

#ifdef _WIN32
inline constexpr bool kWindowsHost = true;
#else
inline constexpr bool kWindowsHost = false;
#endif

/// Quotes a path for a shell command in the skill text. A path with only safe
/// characters stays as it is. On Windows, the separators become '/', and the
/// quotes are double quotes: bash and cmd accept them, and PowerShell accepts
/// them after `&` (the skill text tells the agent this).
std::string shell_quote(const std::string &path, bool windows = kWindowsHost);

/// Renders one Markdown file: resolves <!--xo-cli-only-->, <!--xo-mcp-only-->,
/// <!--xo-bundled-only-->, <!--xo-direct-only-->, <!--xo-path-only-->,
/// <!--xo-name-only--> and <!--xo-quoted-only--> pairs, then replaces {{xo}}
/// and {{xo_version}}.
std::string render_markdown(const std::string &text, const std::string &xo_command, const std::string &version,
                            bool bundled = false, Interface iface = Interface::Cli);

/// Renders the skill tree. Only .md files change; other files are copied.
/// `references/xo-mcp-codemode.md` is included only for `Interface::Mcp`;
/// other `references/xo-*.md` files are included only for `Interface::Cli`.
FileMap render_skill(const FileMap &source, const std::string &xo_command, const std::string &version,
                     bool bundled = false, Interface iface = Interface::Cli);

/// The hash that the manifest stores for a file. "\r\n" counts as "\n", so a
/// git checkout with other line ends is not a change.
std::string content_hash(const std::string &data);

/// True when dotted version a is older than b ("1.2" < "1.10").
bool version_older(const std::string &a, const std::string &b);

/// HOME, or USERPROFILE on Windows.
std::filesystem::path home_dir();

struct Context {
    /// The folder of the shipped skill (it has SKILL.md).
    std::filesystem::path source_dir;
    /// The xo executable that the skill names. Empty when it is not known;
    /// the skill then says to run "xo". Set it with set_xo().
    std::filesystem::path xo_path;
    /// True when "xo" on PATH starts xo_path.
    bool xo_on_path = false;
    /// True when the target project's addon bundles a runnable xo binary for
    /// this host in addons/xo/cli/<platform>/. For Scope::Project, this enables
    /// portable bundled-first rendering; Scope::Global always renders
    /// bundled-first with xo_path as its fallback.
    bool bundled_cli = false;
    /// The text that replaces {{xo_version}}.
    std::string version;
    /// Optional explicit interface variant requested by the caller. When unset
    /// (`std::nullopt`), `probe()` validates against the installed skill's own
    /// interface (so `skill list`, `doctor`, and the editor dialog do not mark
    /// an MCP skill as outdated), and `install()` preserves an existing skill's
    /// interface (defaulting to Mcp on fresh install).
    /// Note: not named `interface` because Windows <objbase.h> defines that macro.
    std::optional<Interface> desired_interface;
    std::filesystem::path home;
    std::optional<std::filesystem::path> project_root;
    /// Optional agent/XDG config directory overrides (populated from the
    /// environment via populate_env_overrides(), or set explicitly in tests).
    std::optional<std::filesystem::path> xdg_config_home;
    std::optional<std::filesystem::path> claude_config_dir;
    std::optional<std::filesystem::path> codex_home;
    std::optional<std::filesystem::path> opencode_config;
    std::optional<std::filesystem::path> opencode_config_dir;
    std::optional<std::filesystem::path> hermes_home;
    std::optional<std::filesystem::path> copilot_home;
    std::optional<std::filesystem::path> pi_agent_dir;
    /// DeepSeek Harness home ($DSH_HOME, default ~/.dsh). It holds skills/ and
    /// the machine-wide cordis.patch.yml that `xo skill install --agent dsh`
    /// registers the MCP server in.
    std::optional<std::filesystem::path> dsh_home;
};

/// Populates the optional env-override fields on ctx from process environment
/// variables (XDG_CONFIG_HOME, CLAUDE_CONFIG_DIR, CODEX_HOME, OPENCODE_CONFIG,
/// OPENCODE_CONFIG_DIR, HERMES_HOME, COPILOT_HOME, PI_CODING_AGENT_DIR,
/// DSH_HOME).
void populate_env_overrides(Context &ctx);

/// Returns all normalized root directories that skill and MCP config writes are
/// permitted to target (home, project_root, and any active override roots).
std::vector<std::filesystem::path> allowed_write_roots(const Context &ctx);

/// Sets xo_path, and finds if "xo" on PATH is that executable.
void set_xo(Context &ctx, const std::filesystem::path &xo);

/// The path that the skill names for this scope, or an empty path when the
/// skill says to run "xo". The project scope uses the name when xo is on
/// PATH: the project folder is usually in a shared repository, and the path
/// of one user is wrong for the others.
std::filesystem::path xo_path_for(const Context &ctx, Scope scope);

/// The text that replaces {{xo}} for this scope: a quoted path, or "xo".
std::string xo_command(const Context &ctx, Scope scope);

enum class Status {
    NotInstalled,
    Current,
    /// Not changed since the install, but it names another xo executable.
    ForOtherXo,
    /// Not changed since the install, and this xo ships a newer skill.
    Outdated,
    /// Not changed since the install, and a newer xo installed it.
    Newer,
    /// The folder has files that xo did not install, or the installed files
    /// were changed. This status comes before the version statuses.
    Modified,
    ScopeUnavailable,
};

const char *status_name(Status status);

/// True when an install deletes something that the user can want to keep.
/// The caller must then get a confirmation (--force in the CLI).
inline bool install_needs_force(Status s) { return s == Status::Modified || s == Status::Newer; }
/// The same for remove.
inline bool remove_needs_force(Status s) { return s == Status::Modified; }

struct ProbeResult {
    Status status = Status::NotInstalled;
    std::filesystem::path directory;
    /// Why the scope is not available (ScopeUnavailable only).
    std::string reason;
    /// From the manifest. Empty when the folder has no manifest.
    std::string installed_version;
    /// The xo path of the installed skill, or "xo" (from the manifest).
    std::string installed_xo_command;
    /// The interface variant recorded in the manifest ("cli" or "mcp").
    Interface installed_interface = Interface::Cli;
    /// True when the skill folder contains a valid .xo-install.json manifest.
    bool has_manifest = false;
    /// True when the Xogot skill is in the same skills folder.
    bool xogot_skill_present = false;
    /// Non-empty when the agent discovers project skills somewhere other than
    /// the folder xo installs into (DSH uses the nearest Git root).
    std::string discovery_note;
};

/// Resolves the interface that `install()` will write for `existing` (matching
/// preflight and install identically: explicit desired_interface, else existing
/// manifest / exact-match interface, else Interface::Mcp on fresh/un-manifested).
Interface effective_install_interface(const Context &ctx, const ProbeResult &existing);

/// True when `existing` has a known installed interface (either recorded in
/// `.xo-install.json` or matching a shipped skill verbatim).
inline bool has_known_interface(const ProbeResult &existing) {
    return existing.status != Status::NotInstalled && existing.status != Status::ScopeUnavailable &&
           (existing.has_manifest || existing.status == Status::Current);
}

/// Display string for `existing.installed_interface`: "mcp" or "cli" when
/// known, "" when not installed/unavailable, or "unknown" for an un-manifested
/// user folder that does not match a shipped skill.
inline const char *installed_interface_label(const ProbeResult &existing) {
    if (existing.status == Status::NotInstalled || existing.status == Status::ScopeUnavailable)
        return "";
    if (!has_known_interface(existing))
        return "unknown";
    return interface_name(existing.installed_interface);
}

/// True when `existing` is a known xo-installed MCP skill (either recorded in
/// `.xo-install.json` or matching a shipped MCP skill verbatim). Used to guard
/// automatic MCP config cleanup and diagnostics so user-created un-manifested
/// folders never trigger unregistering a user's MCP server entry.
inline bool is_known_mcp_install(const ProbeResult &existing) {
    return has_known_interface(existing) && existing.installed_interface == Interface::Mcp;
}

/// Reads the skill folder. When ctx.source_dir has no skill, the comparison
/// with the shipped files is skipped (remove does not need them).
ProbeResult probe(const Context &ctx, const Agent &agent, Scope scope);

/// Writes the rendered skill and its manifest, and replaces all that is in
/// the folder. The tree is written to a hidden folder next to the target,
/// then moved into place, so a failure does not leave half a skill. Check
/// install_needs_force() first. Throws SkillError.
ProbeResult install(const Context &ctx, const Agent &agent, Scope scope);

/// Deletes the skill folder. Check remove_needs_force() first. Throws
/// SkillError.
void remove(const Context &ctx, const Agent &agent, Scope scope);

} // namespace xo::skills
