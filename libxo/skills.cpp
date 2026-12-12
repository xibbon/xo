#include "skills.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string_view>
#include <system_error>

#include "paths.hpp"
#include "protocol.hpp"

namespace fs = std::filesystem;

namespace xo::skills {

namespace {

const char *const kPlaceholder = "{{xo}}";
const char *const kVersionPlaceholder = "{{xo_version}}";
const char *const kCliOpen = "<!--xo-cli-only-->";
const char *const kCliClose = "<!--/xo-cli-only-->";
const char *const kMcpOpen = "<!--xo-mcp-only-->";
const char *const kMcpClose = "<!--/xo-mcp-only-->";
const char *const kBundledOpen = "<!--xo-bundled-only-->";
const char *const kBundledClose = "<!--/xo-bundled-only-->";
const char *const kDirectOpen = "<!--xo-direct-only-->";
const char *const kDirectClose = "<!--/xo-direct-only-->";
const char *const kPathOpen = "<!--xo-path-only-->";
const char *const kPathClose = "<!--/xo-path-only-->";
const char *const kNameOpen = "<!--xo-name-only-->";
const char *const kNameClose = "<!--/xo-name-only-->";
const char *const kQuotedOpen = "<!--xo-quoted-only-->";
const char *const kQuotedClose = "<!--/xo-quoted-only-->";
const char *const kBareCommand = "xo";

void replace_all(std::string &text, const std::string &from, const std::string &to) {
    if (from.empty())
        return;
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
}

bool is_markdown(const std::string &rel) {
    if (rel.size() < 3)
        return false;
    std::string ext = rel.substr(rel.size() - 3);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return ext == ".md";
}

// Keeps or drops the text in each marker pair, which may span multiple lines.
// When a marker occupies its own line, its trailing newline is dropped with the
// marker so no stray blank lines remain. An unclosed open marker stays visible.
std::string resolve_section(const std::string &text, const std::string &open, const std::string &close, bool keep) {
    if (text.find(open) == std::string::npos)
        return text;
    auto line_end_after = [&](size_t i) -> std::optional<size_t> {
        if (i == text.size())
            return i;
        if (text[i] == '\n')
            return i + 1;
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
            return i + 2;
        return std::nullopt;
    };
    std::string out;
    size_t pos = 0;
    while (true) {
        size_t o = text.find(open, pos);
        if (o == std::string::npos)
            break;
        size_t after_open = o + open.size();
        size_t c = text.find(close, after_open);
        if (c == std::string::npos) {
            out.append(text, pos, after_open - pos);
            pos = after_open;
            continue;
        }
        size_t after_close = c + close.size();
        if ((o == 0 || text[o - 1] == '\n') && after_open < text.size()) {
            if (auto next = line_end_after(after_open))
                after_open = *next;
        }
        if (c == 0 || text[c - 1] == '\n') {
            if (auto next = line_end_after(after_close))
                after_close = *next;
        }
        out.append(text, pos, o - pos);
        if (keep)
            out.append(text, after_open, c - after_open);
        pos = after_close;
    }
    out.append(text, pos, std::string::npos);
    return out;
}

// Keeps or drops the text in each inline marker pair. The markers are always
// dropped. An open marker with no close marker on the same line stays, so the
// mistake shows in the output.
std::string resolve_inline(const std::string &text, const std::string &open, const std::string &close, bool keep) {
    if (text.find(open) == std::string::npos)
        return text;
    std::string out;
    size_t pos = 0;
    while (true) {
        size_t o = text.find(open, pos);
        if (o == std::string::npos)
            break;
        size_t after = o + open.size();
        size_t line_end = text.find('\n', after);
        if (line_end == std::string::npos)
            line_end = text.size();
        size_t c = text.find(close, after);
        if (c == std::string::npos || c > line_end) {
            out.append(text, pos, after - pos);
            pos = after;
            continue;
        }
        out.append(text, pos, o - pos);
        if (keep)
            out.append(text, after, c - after);
        pos = c + close.size();
    }
    out.append(text, pos, std::string::npos);
    return out;
}

std::string read_file(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw SkillError("cannot read " + path_string(p));
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file(const fs::path &p, const std::string &data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
    if (!out)
        throw SkillError("cannot write " + path_string(p));
}

bool path_inside(const fs::path &child, const fs::path &parent) {
    if (parent.empty() || !parent.is_absolute())
        return false;
    auto c = child.begin();
    for (auto p = parent.begin(); p != parent.end(); ++p, ++c) {
        if (p->empty())
            continue; // a trailing separator
        if (c == child.end() || *c != *p)
            return false;
    }
    return true;
}

fs::path resolved(const fs::path &p) { return u8path(normalize_path(path_string(p))); }

std::string random_suffix() {
    std::random_device rd;
    std::mt19937_64 gen((uint64_t(rd()) << 32) ^ rd());
    const char *digits = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 12; ++i)
        s += digits[gen() % 16];
    return s;
}

// The skill folder for the agent and scope, or the reason there is none.
fs::path skill_dir(const Context &ctx, const Agent &agent, Scope scope, std::string &reason) {
    fs::path base;
    if (scope == Scope::Project) {
        if (!ctx.project_root) {
            reason = "no Godot project: open a project or give the project folder";
            return {};
        }
        base = *ctx.project_root / u8path(agent.project_dir);
    } else {
        if (!agent.global_dir) {
            reason = std::string(agent.name) + " has no user-wide skills folder; use the project scope";
            return {};
        }
        const std::string id(agent.id);
        if (id == "opencode" && ctx.opencode_config_dir) {
            base = *ctx.opencode_config_dir / "skills";
        } else if (id == "opencode" && ctx.xdg_config_home) {
            base = *ctx.xdg_config_home / "opencode" / "skills";
        } else if (id == "claude" && ctx.claude_config_dir) {
            base = *ctx.claude_config_dir / "skills";
        } else if (id == "pi" && ctx.pi_agent_dir) {
            base = *ctx.pi_agent_dir / "skills";
        } else if (id == "hermes" && ctx.hermes_home) {
            base = *ctx.hermes_home / "skills";
        } else if (id == "copilot" && ctx.copilot_home) {
            base = *ctx.copilot_home / "skills";
        } else if (id == "dsh" && ctx.dsh_home) {
            base = *ctx.dsh_home / "skills";
        } else {
            if (ctx.home.empty()) {
                reason = "cannot find the home folder";
                return {};
            }
            const fs::path norm_home = resolved(ctx.home);
            if (norm_home == norm_home.root_path()) {
                reason = "refusing to install global skills when HOME is filesystem root '" + path_string(norm_home) +
                         "'; set HOME to a user directory or use an agent override env var";
                return {};
            }
            base = ctx.home / u8path(agent.global_dir);
        }
    }
    fs::path dir = base / kSkillId;
    // A symlinked skills folder must not send the files outside the allowed roots
    // (home, project, and any explicit agent/XDG override roots).
    const fs::path r = resolved(dir);
    bool allowed = false;
    for (const auto &root : allowed_write_roots(ctx)) {
        if (path_inside(r, root)) {
            allowed = true;
            break;
        }
    }
    if (!allowed) {
        reason = "refusing to write outside the allowed config roots: " + path_string(r);
        return {};
    }
    return dir;
}

bool has_source(const Context &ctx) {
    std::error_code ec;
    return fs::is_regular_file(ctx.source_dir / kEntryFile, ec);
}

FileMap load_source(const Context &ctx) {
    if (!has_source(ctx))
        throw SkillError("cannot find the shipped skill at " + path_string(ctx.source_dir));
    return read_tree(ctx.source_dir);
}

struct Manifest {
    std::string version;
    /// Empty when the skill says to run "xo" (or uses only the bundled CLI).
    std::string xo_path;
    /// True when the skill tells the agent to prefer addons/xo/cli/.
    bool bundled = false;
    /// Interface variant ("cli" or "mcp"). Not named `interface` (Windows macro).
    Interface iface = Interface::Cli;
    /// Relative path to content_hash().
    std::map<std::string, std::string> files;
};

std::map<std::string, std::string> hashes_of(const FileMap &files) {
    std::map<std::string, std::string> out;
    for (const auto &[rel, data] : files)
        out[rel] = content_hash(data);
    return out;
}

std::string manifest_text(const Manifest &m) {
    json j = {{"manifest", 1}, {"version", m.version}, {"xo_path", m.xo_path}, {"files", m.files}};
    if (m.bundled)
        j["bundled"] = true;
    if (m.iface != Interface::Cli)
        j["interface"] = interface_name(m.iface);
    return j.dump(2) + "\n";
}

std::optional<Manifest> read_manifest(const fs::path &dir) {
    std::ifstream in(dir / kManifestFile, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    const json j = json::parse(ss.str(), nullptr, false);
    if (!j.is_object() || !j.contains("version") || !j["version"].is_string() || !j.contains("xo_path") ||
        !j["xo_path"].is_string() || !j.contains("files") || !j["files"].is_object())
        return std::nullopt;
    Manifest m;
    m.version = j["version"].get<std::string>();
    m.xo_path = j["xo_path"].get<std::string>();
    if (j.contains("bundled")) {
        if (!j["bundled"].is_boolean())
            return std::nullopt;
        m.bundled = j["bundled"].get<bool>();
    }
    if (j.contains("interface")) {
        if (!j["interface"].is_string())
            return std::nullopt;
        auto parsed = parse_interface(j["interface"].get<std::string>());
        if (!parsed)
            return std::nullopt;
        m.iface = *parsed;
    }
    for (const auto &[rel, hash] : j["files"].items()) {
        if (!hash.is_string())
            return std::nullopt;
        m.files[rel] = hash.get<std::string>();
    }
    return m;
}

std::string command_of(const fs::path &xo) { return xo.empty() ? kBareCommand : shell_quote(path_string(xo)); }

bool use_bundled(const Context &ctx, Scope scope) { return scope == Scope::Global || ctx.bundled_cli; }

// True when the installed skill starts the xo executable of the context.
bool same_xo(const Context &ctx, Scope scope, const Manifest &installed) {
    if (scope == Scope::Project && installed.bundled != use_bundled(ctx, scope))
        return false;
    const fs::path want = xo_path_for(ctx, scope);
    const fs::path have = u8path(installed.xo_path);
    if (want.empty() && have.empty())
        return true;
    if (!want.empty() && !have.empty()) {
        if (same_executable(want, have))
            return true;
        // When this context only has a project-bundled binary (for example the
        // editor dialog or another project's addons/xo/cli), keep an installed
        // global fallback that still runs instead of overwriting it.
        if (scope == Scope::Global && is_bundled_cli_path(want) && is_executable(have))
            return true;
        return false;
    }
    if (have.empty())
        return ctx.xo_on_path; // the skill runs "xo" from PATH
    // The context wants the name. Keep an installed path that still works.
    return ctx.xo_path.empty() ? is_executable(have) : same_executable(ctx.xo_path, have);
}

} // namespace

const std::vector<Agent> &agents() {
    // Canonical agent catalog aligned with Xogot's AgentCatalog.swift and
    // verified against each agent CLI on macOS/Linux/Windows.
    static const std::vector<Agent> list = {
        {"claude", "Claude Code", ".claude/skills", ".claude/skills", McpMode::Automatic, McpSchema::StandardJson,
         McpSchema::StandardJson, ".mcp.json", ".claude.json", false},
        {"codex", "OpenAI Codex CLI", ".agents/skills", ".agents/skills", McpMode::Automatic, McpSchema::CodexToml,
         McpSchema::CodexToml, ".codex/config.toml", ".codex/config.toml", false},
        {"gemini", "Gemini CLI", ".gemini/skills", ".gemini/skills", McpMode::Automatic, McpSchema::StandardJson,
         McpSchema::StandardJson, ".gemini/settings.json", ".gemini/settings.json", false},
        {"copilot", "GitHub Copilot", ".github/skills", ".copilot/skills", McpMode::ManualProbeable,
         McpSchema::VsCodeServersJson, McpSchema::CopilotCliJson, ".vscode/mcp.json", ".copilot/mcp-config.json",
         false},
        {"pi", "Pi", ".pi/skills", ".pi/agent/skills", McpMode::Automatic, McpSchema::StandardJson,
         McpSchema::StandardJson, ".pi/mcp.json", ".pi/agent/mcp.json", false},
        {"cursor", "Cursor", ".cursor/skills", nullptr, McpMode::Automatic, McpSchema::StandardJson,
         McpSchema::StandardJson, ".cursor/mcp.json", nullptr, false},
        {"qwen", "Qwen Code", ".qwen/skills", ".qwen/skills", McpMode::Automatic, McpSchema::StandardJson,
         McpSchema::StandardJson, ".qwen/settings.json", ".qwen/settings.json", false},
        {"cline", "Cline", ".cline/skills", ".cline/skills", McpMode::ManualUnprobeable, McpSchema::StandardJson,
         McpSchema::StandardJson, nullptr, "VS Code globalStorage/saoudrizwan.claude-dev/settings/cline_mcp_settings.json",
         true},
        {"opencode", "OpenCode", ".opencode/skills", ".config/opencode/skills", McpMode::Automatic,
         McpSchema::OpenCodeJson, McpSchema::OpenCodeJson, "opencode.json", ".config/opencode/opencode.json", false},
        {"hermes", "Hermes Agent", ".hermes/skills", ".hermes/skills", McpMode::ManualProbeable,
         McpSchema::HermesYaml, McpSchema::HermesYaml, nullptr, ".hermes/config.yaml", true},
        {"dsh", "DeepSeek Harness", ".dsh/skills", ".dsh/skills", McpMode::Automatic, McpSchema::DshPatchYaml,
         McpSchema::DshPatchYaml, nullptr, ".dsh/cordis.patch.yml", true, true},
    };
    return list;
}

void populate_env_overrides(Context &ctx) {
    // Per XDG Base Directory Specification, relative override paths are ignored
    // so they can never widen allowed write roots to cwd or empty paths.
    auto read_abs_path = [](const char *var) -> std::optional<fs::path> {
        if (auto v = get_env(var)) {
            fs::path p = u8path(*v);
            if (p.is_absolute())
                return p;
        }
        return std::nullopt;
    };
    if (!ctx.xdg_config_home)
        ctx.xdg_config_home = read_abs_path("XDG_CONFIG_HOME");
    if (!ctx.claude_config_dir)
        ctx.claude_config_dir = read_abs_path("CLAUDE_CONFIG_DIR");
    if (!ctx.codex_home)
        ctx.codex_home = read_abs_path("CODEX_HOME");
    if (!ctx.opencode_config)
        ctx.opencode_config = read_abs_path("OPENCODE_CONFIG");
    if (!ctx.opencode_config_dir)
        ctx.opencode_config_dir = read_abs_path("OPENCODE_CONFIG_DIR");
    if (!ctx.hermes_home)
        ctx.hermes_home = read_abs_path("HERMES_HOME");
    if (!ctx.copilot_home)
        ctx.copilot_home = read_abs_path("COPILOT_HOME");
    if (!ctx.pi_agent_dir)
        ctx.pi_agent_dir = read_abs_path("PI_CODING_AGENT_DIR");
    if (!ctx.dsh_home)
        ctx.dsh_home = read_abs_path("DSH_HOME");
}

std::vector<fs::path> allowed_write_roots(const Context &ctx) {
    std::vector<fs::path> roots;
    auto push = [&](const std::optional<fs::path> &p) {
        if (!p || p->empty() || !p->is_absolute())
            return;
        const fs::path r = resolved(*p);
        if (!r.empty() && r.is_absolute() && r != r.root_path())
            roots.push_back(r);
    };
    if (!ctx.home.empty() && ctx.home.is_absolute()) {
        const fs::path r = resolved(ctx.home);
        if (!r.empty() && r.is_absolute() && r != r.root_path())
            roots.push_back(r);
    }
    push(ctx.project_root);
    push(ctx.xdg_config_home);
    push(ctx.claude_config_dir);
    push(ctx.codex_home);
    push(ctx.opencode_config_dir);
    // Note: ctx.opencode_config names a single file, not a directory root;
    // mcp_config allows exact matches to it rather than whitelisting its parent.
    push(ctx.hermes_home);
    push(ctx.copilot_home);
    push(ctx.pi_agent_dir);
    push(ctx.dsh_home);
    return roots;
}

const Agent *find_agent(const std::string &id) {
    for (const auto &a : agents())
        if (id == a.id)
            return &a;
    return nullptr;
}

const char *scope_name(Scope scope) { return scope == Scope::Project ? "project" : "global"; }

std::optional<Scope> parse_scope(const std::string &name) {
    if (name == "project")
        return Scope::Project;
    if (name == "global")
        return Scope::Global;
    return std::nullopt;
}

const char *interface_name(Interface iface) { return iface == Interface::Mcp ? "mcp" : "cli"; }

std::optional<Interface> parse_interface(const std::string &name) {
    if (name == "cli")
        return Interface::Cli;
    if (name == "mcp")
        return Interface::Mcp;
    return std::nullopt;
}

const char *status_name(Status status) {
    switch (status) {
    case Status::NotInstalled:
        return "not_installed";
    case Status::Current:
        return "current";
    case Status::ForOtherXo:
        return "other_xo";
    case Status::Outdated:
        return "outdated";
    case Status::Newer:
        return "newer";
    case Status::Modified:
        return "modified";
    case Status::ScopeUnavailable:
        return "unavailable";
    }
    return "unknown";
}

FileMap read_tree(const fs::path &dir) {
    FileMap files;
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return files;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        const std::string name = path_string(it->path().filename());
        if (!name.empty() && name[0] == '.') {
            if (it->is_directory(ec))
                it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec))
            continue;
        std::string rel = path_string(it->path().lexically_relative(dir));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        files[rel] = read_file(it->path());
    }
    if (ec)
        throw SkillError("cannot read " + path_string(dir) + ": " + ec.message());
    return files;
}

std::string shell_quote(const std::string &path, bool windows) {
    std::string p = path;
    if (windows)
        std::replace(p.begin(), p.end(), '\\', '/');
    const bool safe = !p.empty() && std::all_of(p.begin(), p.end(), [](unsigned char c) {
        return std::isalnum(c) || std::string_view("/._-+:@%,=").find(char(c)) != std::string_view::npos;
    });
    if (safe)
        return p;
    // cmd does not know single quotes. A Windows path cannot have a double
    // quote, and only '$' and '`' are special for bash in double quotes.
    if (windows && p.find_first_of("$`") == std::string::npos)
        return "\"" + p + "\"";
    std::string out = "'";
    for (char c : p) {
        if (c == '\'')
            out += "'\\''";
        else
            out += c;
    }
    return out + "'";
}

std::string render_markdown(const std::string &text, const std::string &xo_command, const std::string &version,
                            bool bundled, Interface iface) {
    const bool bare = xo_command == kBareCommand;
    // Select the interface and invocation forms before substitution, so a
    // placeholder in a dropped block is never rendered.
    std::string out = resolve_section(text, kCliOpen, kCliClose, iface == Interface::Cli);
    out = resolve_section(out, kMcpOpen, kMcpClose, iface == Interface::Mcp);
    out = resolve_section(out, kBundledOpen, kBundledClose, bundled);
    out = resolve_section(out, kDirectOpen, kDirectClose, !bundled);
    const bool quoted = !bare && !xo_command.empty() && (xo_command[0] == '\'' || xo_command[0] == '"');
    out = resolve_inline(out, kQuotedOpen, kQuotedClose, quoted);
    out = resolve_inline(resolve_inline(out, kPathOpen, kPathClose, !bare), kNameOpen, kNameClose, bare);
    replace_all(out, kVersionPlaceholder, version);
    replace_all(out, kPlaceholder, xo_command);
    return out;
}

namespace {

constexpr const char *kMcpReferencePath = "references/xo-mcp-codemode.md";

bool should_include_skill_file(const std::string &rel, Interface iface) {
    if (rel == kMcpReferencePath)
        return iface == Interface::Mcp;
    if (rel.rfind("references/xo-", 0) == 0)
        return iface != Interface::Mcp;
    return true;
}

} // namespace

FileMap render_skill(const FileMap &source, const std::string &xo_command, const std::string &version, bool bundled,
                     Interface iface) {
    FileMap out;
    for (const auto &[rel, data] : source) {
        if (!should_include_skill_file(rel, iface))
            continue;
        out[rel] = is_markdown(rel) ? render_markdown(data, xo_command, version, bundled, iface) : data;
    }
    return out;
}

std::string content_hash(const std::string &data) {
    // FNV-1a, 64 bits. It finds changes; it is not for security.
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < data.size(); ++i) {
        if (data[i] == '\r' && i + 1 < data.size() && data[i + 1] == '\n')
            continue;
        h ^= static_cast<unsigned char>(data[i]);
        h *= 1099511628211ull;
    }
    const char *digits = "0123456789abcdef";
    std::string out = "fnv1a64:";
    for (int shift = 60; shift >= 0; shift -= 4)
        out += digits[(h >> shift) & 15];
    return out;
}

bool version_older(const std::string &a, const std::string &b) {
    auto split_pre = [](const std::string &s) -> std::pair<std::string, std::string> {
        const size_t dash = s.find('-');
        if (dash == std::string::npos)
            return {s, ""};
        return {s.substr(0, dash), s.substr(dash + 1)};
    };
    auto parts = [](const std::string &s) {
        std::vector<long> out;
        std::istringstream in(s);
        std::string item;
        while (std::getline(in, item, '.')) {
            char *end = nullptr;
            long v = std::strtol(item.c_str(), &end, 10);
            out.push_back(end == item.c_str() ? 0 : v);
        }
        return out;
    };
    const auto [core_a, pre_a] = split_pre(a);
    const auto [core_b, pre_b] = split_pre(b);
    const auto pa = parts(core_a), pb = parts(core_b);
    for (size_t i = 0; i < std::max(pa.size(), pb.size()); ++i) {
        const long l = i < pa.size() ? pa[i] : 0;
        const long r = i < pb.size() ? pb[i] : 0;
        if (l != r)
            return l < r;
    }
    // SemVer: a prerelease suffix (e.g. 1.2.0-preview) is older than the final
    // release (1.2.0); two prereleases compare lexicographically.
    if (pre_a.empty() != pre_b.empty())
        return !pre_a.empty();
    return pre_a < pre_b;
}

fs::path home_dir() {
#ifdef _WIN32
    if (auto p = get_env("USERPROFILE"))
        return u8path(*p);
#endif
    if (auto p = get_env("HOME"))
        return u8path(*p);
    return {};
}

void set_xo(Context &ctx, const fs::path &xo) {
    ctx.xo_path = xo;
    ctx.xo_on_path = false;
    if (xo.empty())
        return;
    if (auto on_path = find_on_path(kBareCommand))
        ctx.xo_on_path = same_executable(*on_path, xo);
}

fs::path xo_path_for(const Context &ctx, Scope scope) {
    if (scope == Scope::Project && (ctx.bundled_cli || ctx.xo_on_path))
        return {};
    return ctx.xo_path;
}

std::string xo_command(const Context &ctx, Scope scope) { return command_of(xo_path_for(ctx, scope)); }

namespace {

// The nearest ancestor that DSH treats as its project root. DSH reads project
// skills from <git-root>/.dsh/skills, while xo installs below the Godot project.
std::optional<fs::path> nearest_git_root(const fs::path &start) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(start, ec);
    if (ec)
        p = start;
    while (!p.empty()) {
        if (fs::exists(p / ".git", ec))
            return p;
        const fs::path parent = p.parent_path();
        if (parent.empty() || parent == p)
            break;
        p = parent;
    }
    return std::nullopt;
}

// DSH is the only agent whose project root is the nearest Git root, not the
// Godot project directory that xo writes into.
void add_dsh_discovery_note(const Context &ctx, const Agent &agent, Scope scope, ProbeResult &r) {
    if (scope != Scope::Project || std::string(agent.id) != "dsh" || !ctx.project_root || r.directory.empty())
        return;
    const auto git_root = nearest_git_root(*ctx.project_root);
    if (!git_root)
        return;
    std::error_code ec;
    fs::path project = fs::weakly_canonical(*ctx.project_root, ec);
    if (ec)
        project = *ctx.project_root;
    if (normalize_path(path_string(*git_root)) == normalize_path(path_string(project)))
        return;
    r.discovery_note = "DSH reads project skills from " + path_string(*git_root / ".dsh" / "skills") + ", not " +
                       path_string(r.directory.parent_path()) + "; use --scope global";
}

} // namespace

ProbeResult probe(const Context &ctx, const Agent &agent, Scope scope) {
    ProbeResult r;
    r.directory = skill_dir(ctx, agent, scope, r.reason);
    if (r.directory.empty()) {
        r.status = Status::ScopeUnavailable;
        return r;
    }
    add_dsh_discovery_note(ctx, agent, scope, r);
    std::error_code ec;
    r.xogot_skill_present = fs::is_regular_file(r.directory.parent_path() / kXogotSkillId / kEntryFile, ec);
    const bool is_dir = fs::is_directory(r.directory, ec);
    if (!fs::exists(fs::symlink_status(r.directory, ec)) || (is_dir && fs::is_empty(r.directory, ec))) {
        r.status = Status::NotInstalled;
        return r;
    }
    // From here the folder has content, and an install or a remove deletes it.
    const FileMap installed = read_tree(r.directory);
    const auto manifest = read_manifest(r.directory);
    if (!manifest) {
        // No record of an install: these can be files of the user. Only an
        // exact copy of the shipped skill is safe to replace.
        auto matches = [&](Interface iface) {
            return has_source(ctx) &&
                   installed == render_skill(load_source(ctx), xo_command(ctx, scope), ctx.version,
                                             use_bundled(ctx, scope), iface);
        };
        std::optional<Interface> matched;
        if (ctx.desired_interface.has_value()) {
            if (matches(*ctx.desired_interface))
                matched = *ctx.desired_interface;
        } else if (matches(Interface::Mcp)) {
            matched = Interface::Mcp;
        } else if (matches(Interface::Cli)) {
            matched = Interface::Cli;
        }
        if (matched) {
            r.installed_version = ctx.version;
            r.installed_interface = *matched;
            r.status = Status::Current;
        } else {
            r.installed_interface = Interface::Mcp;
            r.status = Status::Modified;
        }
        return r;
    }
    r.has_manifest = true;
    r.installed_version = manifest->version;
    r.installed_interface = manifest->iface;
    if (manifest->bundled) {
        r.installed_xo_command = manifest->xo_path.empty() ? "bundled (addons/xo/cli)"
                                                           : "bundled (fallback: " + manifest->xo_path + ")";
    } else {
        r.installed_xo_command = manifest->xo_path.empty() ? kBareCommand : manifest->xo_path;
    }
    if (hashes_of(installed) != manifest->files) {
        r.status = Status::Modified;
        return r;
    }
    if (version_older(manifest->version, ctx.version)) {
        r.status = Status::Outdated;
        return r;
    }
    if (version_older(ctx.version, manifest->version)) {
        r.status = Status::Newer;
        return r;
    }
    if (ctx.desired_interface.has_value() && manifest->iface != *ctx.desired_interface) {
        r.status = Status::Outdated;
        return r;
    }
    if (!same_xo(ctx, scope, *manifest)) {
        r.status = Status::ForOtherXo;
        return r;
    }
    // The same version with other shipped files: a development build.
    if (has_source(ctx) &&
        installed != render_skill(load_source(ctx), command_of(u8path(manifest->xo_path)), ctx.version,
                                  manifest->bundled, manifest->iface)) {
        r.status = Status::Outdated;
        return r;
    }
    r.status = Status::Current;
    return r;
}

Interface effective_install_interface(const Context &ctx, const ProbeResult &existing) {
    if (ctx.desired_interface.has_value())
        return *ctx.desired_interface;
    if (existing.status != Status::NotInstalled && (existing.has_manifest || existing.status == Status::Current))
        return existing.installed_interface;
    return Interface::Mcp;
}

ProbeResult install(const Context &ctx, const Agent &agent, Scope scope) {
    std::string reason;
    const fs::path dir = skill_dir(ctx, agent, scope, reason);
    if (dir.empty())
        throw SkillError(reason);
    const fs::path xo = xo_path_for(ctx, scope);
    const bool bundled = use_bundled(ctx, scope);
    const ProbeResult existing = probe(ctx, agent, scope);
    const Interface target_iface = effective_install_interface(ctx, existing);
    const FileMap files = render_skill(load_source(ctx), command_of(xo), ctx.version, bundled, target_iface);
    const Manifest manifest{ctx.version, path_string(xo), bundled, target_iface, hashes_of(files)};

    std::error_code ec;
    const fs::path parent = dir.parent_path();
    fs::create_directories(parent, ec);
    if (ec)
        throw SkillError("cannot create " + path_string(parent) + ": " + ec.message());

    // Hidden names, so an agent never loads a half-written or old copy.
    const std::string suffix = random_suffix();
    const fs::path staging = parent / ("." + std::string(kSkillId) + ".installing-" + suffix);
    const fs::path old = parent / ("." + std::string(kSkillId) + ".removing-" + suffix);
    try {
        for (const auto &[rel, data] : files) {
            const fs::path dest = staging / u8path(rel);
            fs::create_directories(dest.parent_path(), ec);
            if (ec)
                throw SkillError("cannot create " + path_string(dest.parent_path()) + ": " + ec.message());
            write_file(dest, data);
        }
        write_file(staging / kManifestFile, manifest_text(manifest));
        // rename() does not replace a folder that has files, on any system.
        // Move the old folder away, move the new one in, then delete the old.
        const bool had_old = fs::exists(fs::symlink_status(dir, ec));
        if (had_old) {
            fs::rename(dir, old, ec);
            if (ec)
                throw SkillError("cannot move " + path_string(dir) + ": " + ec.message());
        }
        fs::rename(staging, dir, ec);
        if (ec) {
            std::error_code ignored;
            if (had_old)
                fs::rename(old, dir, ignored);
            throw SkillError("cannot move the skill into " + path_string(dir) + ": " + ec.message());
        }
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        throw;
    }
    fs::remove_all(old, ec);
    return probe(ctx, agent, scope);
}

void remove(const Context &ctx, const Agent &agent, Scope scope) {
    std::string reason;
    const fs::path dir = skill_dir(ctx, agent, scope, reason);
    if (dir.empty())
        throw SkillError(reason);
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (ec)
        throw SkillError("cannot remove " + path_string(dir) + ": " + ec.message());
}

} // namespace xo::skills
