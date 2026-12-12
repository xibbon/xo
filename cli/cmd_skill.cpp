// skill: installs the godot-xo agent skill and manages automatic MCP server
// registration for coding agents (port of Xogot's External Agents settings).
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <memory>

#include "commands.hpp"
#include "context.hpp"
#include "launch.hpp"
#include "mcp_config.hpp"
#include "paths.hpp"
#include "skills.hpp"

#ifndef XO_VERSION
#define XO_VERSION "0.0.0"
#endif

namespace fs = std::filesystem;

namespace xo::cli {

namespace {

struct SkillArgs {
    std::string path;
    std::string scope;
    std::string iface; // empty unless explicitly given via --interface
    std::vector<std::string> agents;
    bool force = false;
    bool no_mcp_config = false;
};

struct McpSetupArgs {
    std::string path;
    std::string scope;
    std::string agent = "other";
};

skills::Context make_context(const std::string &path, bool need_source, const std::string &iface = "",
                             bool unpack_bundled = false) {
    remember_cli_path();
    std::optional<std::string> project;
    if (!path.empty()) {
        project = find_project_root(u8path(path));
        if (!project)
            throw XoError("'" + path + "' is not in a Godot project (no project.godot)", exit_code::Usage);
    } else {
        project = find_project_root(fs::current_path());
    }
    if (unpack_bundled && project) {
        std::string unpack_error;
        ensure_bundled_cli_unpacked(u8path(*project) / "addons" / "xo", &unpack_error);
        if (!unpack_error.empty())
            verbose("xo: failed to unpack bundled CLI: " + unpack_error);
    }
    skills::Context ctx = skill_context(project, need_source);
    if (!iface.empty()) {
        if (auto parsed = skills::parse_interface(iface))
            ctx.desired_interface = *parsed;
    }
    return ctx;
}

std::vector<skills::Scope> scopes_of(const std::string &scope_arg, const skills::Context &ctx, bool both_by_default) {
    if (!scope_arg.empty())
        return {*skills::parse_scope(scope_arg)};
    if (both_by_default)
        return {skills::Scope::Project, skills::Scope::Global};
    return {ctx.project_root ? skills::Scope::Project : skills::Scope::Global};
}

struct Target {
    const skills::Agent *agent;
    skills::ProbeResult state;
};

/// The agents of --agent with their state, for install and remove. An agent
/// comes one time. `all` leaves out only the agents that have no folder for
/// the scope (Cursor has no global folder); an agent that the user names is
/// never left out. Each other scope problem is an error, before any change.
std::vector<Target> targets_of(const SkillArgs &args, const skills::Context &ctx, skills::Scope scope) {
    std::vector<const skills::Agent *> agents;
    std::vector<const skills::Agent *> named;
    auto add = [](std::vector<const skills::Agent *> &list, const skills::Agent *a) {
        if (std::find(list.begin(), list.end(), a) == list.end())
            list.push_back(a);
    };
    for (const auto &id : args.agents) {
        if (id == "all") {
            for (const auto &a : skills::agents())
                add(agents, &a);
            continue;
        }
        const skills::Agent *a = skills::find_agent(id);
        if (!a) {
            std::string known;
            for (const auto &k : skills::agents())
                known += (known.empty() ? "" : ", ") + std::string(k.id);
            throw XoError("unknown agent '" + id + "'; use one of: " + known + ", all", exit_code::Usage);
        }
        add(agents, a);
        add(named, a);
    }

    std::vector<Target> targets;
    for (const auto *agent : agents) {
        const bool is_named = std::find(named.begin(), named.end(), agent) != named.end();
        if (!is_named && scope == skills::Scope::Global && !agent->global_dir) {
            verbose("xo: skipping " + std::string(agent->id) + ": it has no user-wide skills folder");
            continue;
        }
        skills::ProbeResult r = skills::probe(ctx, *agent, scope);
        if (r.status == skills::Status::ScopeUnavailable)
            throw XoError(std::string(agent->id) + ": " + r.reason, exit_code::Usage);
        targets.push_back({agent, std::move(r)});
    }
    return targets;
}

std::string mcp_detail_text(const mcp_config::ProbeResult &m, const std::string &note) {
    if (!note.empty())
        return note;
    switch (m.status) {
    case mcp_config::Status::RegisteredCurrent:
    case mcp_config::Status::ManualRegisteredCurrent:
        return "server registered in " + m.display_path;
    case mcp_config::Status::RegisteredForOtherXo:
        return "server in " + m.display_path + " uses " + m.command;
    case mcp_config::Status::RegisteredCustomCurrent:
        return "custom server entry kept in " + m.display_path;
    case mcp_config::Status::RegisteredCustomForOtherXo:
    case mcp_config::Status::ManualRegisteredForOtherXo:
        return "custom server entry in " + m.display_path + " uses " + m.command;
    case mcp_config::Status::NotRegistered:
        return "not registered in " + m.display_path;
    case mcp_config::Status::ManualSetup:
        return m.display_path.empty() ? "manual MCP setup required" : "manual MCP setup in " + m.display_path;
    case mcp_config::Status::ParseError:
    case mcp_config::Status::ProbeError:
    case mcp_config::Status::ScopeUnavailable:
    case mcp_config::Status::Unsupported:
        return m.error;
    }
    return "";
}

json row_json(const skills::Agent &agent, skills::Scope scope, const skills::ProbeResult &r,
              const mcp_config::ProbeResult &mcp, const std::string &mcp_error = "", const std::string &mcp_note = "") {
    std::string detail = r.reason;
    if (r.status == skills::Status::ForOtherXo)
        detail = "installed for " + r.installed_xo_command;
    else if (r.status == skills::Status::Outdated)
        detail = "installed by xo " + r.installed_version + ", this xo is " XO_VERSION;
    else if (r.status == skills::Status::Newer)
        detail = "installed by a newer xo (" + r.installed_version + "), this xo is " XO_VERSION;
    else if (r.status == skills::Status::Modified)
        detail = "the folder has changes that xo did not make";
    if (r.xogot_skill_present)
        detail += std::string(detail.empty() ? "" : "; ") + "the Xogot skill is also installed here";
    if (!r.discovery_note.empty())
        detail += std::string(detail.empty() ? "" : "; ") + r.discovery_note;
    if (skills::mcp_scope_requires_global(agent, scope) && !mcp.error.empty())
        detail += std::string(detail.empty() ? "" : "; ") + mcp.error;

    const std::string mcp_status = mcp_error.empty() ? mcp_config::status_name(mcp.status) : "write_error";
    const std::string mcp_detail = mcp_error.empty() ? mcp_detail_text(mcp, mcp_note) : mcp_error;
    json j = {{"agent", agent.id},
              {"name", agent.name},
              {"scope", skills::scope_name(scope)},
              {"status", skills::status_name(r.status)},
              {"path", r.directory.empty() ? "" : path_string(r.directory)},
              {"version", r.installed_version},
              {"interface", skills::installed_interface_label(r)},
              {"detail", detail},
              {"mcp_status", mcp_status},
              {"mcp_config_path", mcp.config_path.empty() ? mcp.display_path : path_string(mcp.config_path)},
              {"mcp_detail", mcp_detail}};
    if (!mcp_error.empty())
        j["mcp_error"] = mcp_error;
    return j;
}

void print_rows(const json &rows) {
    std::vector<Fields> fields;
    for (const auto &r : rows)
        fields.push_back(fields_of(r, {"agent", "scope", "status", "interface", "mcp_status", "path", "detail"}));
    print_list(rows, fields);
}

void run_list(const SkillArgs &args) {
    const skills::Context ctx = make_context(args.path, true, args.iface);
    json rows = json::array();
    for (const auto &agent : skills::agents()) {
        for (auto scope : scopes_of(args.scope, ctx, true)) {
            const auto sr = skills::probe(ctx, agent, scope);
            const auto mr = mcp_config::probe(ctx, agent, scope);
            rows.push_back(row_json(agent, scope, sr, mr));
        }
    }
    print_rows(rows);
}

void run_install(const SkillArgs &args) {
    const skills::Context ctx = make_context(args.path, true, args.iface, true);
    const auto scope = scopes_of(args.scope, ctx, false).front();
    // Check every target first, so a refusal does not leave half the agents
    // updated.
    const auto targets = targets_of(args, ctx, scope);
    for (const auto &t : targets) {
        if (!args.force) {
            if (t.state.status == skills::Status::Modified)
                throw XoError(path_string(t.state.directory) +
                              " has changes that xo did not make, and an install deletes them. "
                              "Pass --force to replace the folder.");
            if (t.state.status == skills::Status::Newer)
                throw XoError(path_string(t.state.directory) + " has the skill of a newer xo (" +
                              t.state.installed_version + "). Pass --force to replace it with the skill of xo " +
                              XO_VERSION + ".");
        }
        // Preflight automatic MCP config files for parse errors before mutating any agent.
        const skills::Interface eff_iface = skills::effective_install_interface(ctx, t.state);
        if (!args.no_mcp_config && eff_iface == skills::Interface::Mcp &&
            t.agent->mcp_mode == skills::McpMode::Automatic &&
            !skills::mcp_scope_requires_global(*t.agent, scope)) {
            const auto mr = mcp_config::probe(ctx, *t.agent, scope);
            if (mr.status == mcp_config::Status::ParseError) {
                throw XoError(std::string(t.agent->id) + ": cannot edit " + mr.display_path + " (" + mr.error +
                              "). Fix its syntax or pass --no-mcp-config.");
            }
        }
    }

    json rows = json::array();
    bool partial_failure = false;
    for (const auto &t : targets) {
        skills::ProbeResult installed;
        try {
            installed = skills::install(ctx, *t.agent, scope);
        } catch (const skills::SkillError &e) {
            throw XoError(std::string(t.agent->id) + ": " + e.what());
        }

        mcp_config::ProbeResult mcp_res;
        std::string mcp_err;
        std::string mcp_note;

        if (args.no_mcp_config) {
            mcp_res = mcp_config::probe(ctx, *t.agent, scope);
            mcp_note = "skipped (--no-mcp-config)";
        } else if (t.agent->mcp_mode == skills::McpMode::Automatic) {
            if (skills::mcp_scope_requires_global(*t.agent, scope)) {
                // A project install must not write a machine-wide MCP file.
                mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                mcp_note = "skipped: MCP configuration is machine-wide; use --scope global";
            } else if (installed.installed_interface == skills::Interface::Mcp) {
                try {
                    mcp_res = mcp_config::register_server(ctx, *t.agent, scope);
                } catch (const std::exception &e) {
                    mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                    mcp_err = e.what();
                    partial_failure = true;
                }
            } else if (skills::is_known_mcp_install(t.state)) {
                // Explicit MCP -> CLI switch on a known xo MCP install: remove managed entry unless shared.
                if (mcp_config::shares_config_with_other_installed_mcp(ctx, *t.agent, scope)) {
                    mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                    mcp_note = "kept in " + mcp_res.display_path + " (shared with another MCP agent)";
                } else {
                    try {
                        mcp_res = mcp_config::unregister_server(ctx, *t.agent, scope);
                    } catch (const std::exception &e) {
                        mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                        mcp_err = e.what();
                        partial_failure = true;
                    }
                }
            } else {
                mcp_res = mcp_config::probe(ctx, *t.agent, scope);
            }
        } else {
            mcp_res = mcp_config::probe(ctx, *t.agent, scope);
        }

        rows.push_back(row_json(*t.agent, scope, installed, mcp_res, mcp_err, mcp_note));
    }
    print_rows(rows);
    if (partial_failure)
        throw XoError("skill installed, but automatic MCP config update failed for one or more agents",
                      exit_code::Failure);
}

void run_remove(const SkillArgs &args) {
    const skills::Context ctx = make_context(args.path, false);
    const auto scope = scopes_of(args.scope, ctx, false).front();
    const bool all = std::find(args.agents.begin(), args.agents.end(), "all") != args.agents.end();
    const auto targets = targets_of(args, ctx, scope);
    if (!args.force) {
        for (const auto &t : targets) {
            if (skills::remove_needs_force(t.state.status))
                throw XoError(path_string(t.state.directory) +
                              " has changes that xo did not make. Pass --force to delete the folder.");
        }
    }
    json rows = json::array();
    bool partial_failure = false;
    for (const auto &t : targets) {
        if (t.state.status == skills::Status::NotInstalled && all)
            continue;
        try {
            skills::remove(ctx, *t.agent, scope);
        } catch (const skills::SkillError &e) {
            throw XoError(std::string(t.agent->id) + ": " + e.what());
        }

        mcp_config::ProbeResult mcp_res;
        std::string mcp_err;
        std::string mcp_note;

        if (args.no_mcp_config) {
            mcp_res = mcp_config::probe(ctx, *t.agent, scope);
            mcp_note = "skipped (--no-mcp-config)";
        } else if (skills::is_known_mcp_install(t.state) && t.agent->mcp_mode == skills::McpMode::Automatic) {
            if (skills::mcp_scope_requires_global(*t.agent, scope)) {
                // The row is machine-wide; removing a project skill must not delete it.
                mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                mcp_note = "not changed: MCP configuration is machine-wide; use --scope global";
            } else if (mcp_config::shares_config_with_other_installed_mcp(ctx, *t.agent, scope)) {
                mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                mcp_note = "kept in " + mcp_res.display_path + " (shared with another MCP agent)";
            } else {
                try {
                    mcp_res = mcp_config::unregister_server(ctx, *t.agent, scope);
                } catch (const std::exception &e) {
                    mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                    mcp_err = e.what();
                    partial_failure = true;
                }
            }
        } else {
            mcp_res = mcp_config::probe(ctx, *t.agent, scope);
        }

        rows.push_back(row_json(*t.agent, scope, skills::probe(ctx, *t.agent, scope), mcp_res, mcp_err, mcp_note));
    }
    print_rows(rows);
    if (partial_failure)
        throw XoError("skill removed, but automatic MCP config cleanup failed for one or more agents",
                      exit_code::Failure);
}

void run_mcp_setup(const McpSetupArgs &args) {
    const skills::Context ctx = make_context(args.path, false);
    const auto scope = scopes_of(args.scope, ctx, false).front();
    const skills::Agent *agent = nullptr;
    if (args.agent != "other") {
        agent = skills::find_agent(args.agent);
        if (!agent) {
            std::string known;
            for (const auto &k : skills::agents())
                known += (known.empty() ? "" : ", ") + std::string(k.id);
            throw XoError("unknown agent '" + args.agent + "'; use one of: " + known + ", other", exit_code::Usage);
        }
    }

    if (agent && !agent->global_only_mcp && scope == skills::Scope::Global && !agent->global_mcp_path) {
        throw XoError(std::string(agent->name) + " supports project-scoped MCP config only; pass --scope project",
                      exit_code::Usage);
    }
    if (agent && skills::mcp_scope_requires_global(*agent, scope)) {
        throw XoError(std::string(agent->name) +
                          " registers MCP servers in its machine-wide user patch; pass --scope global",
                      exit_code::Usage);
    }

    const auto g = mcp_config::setup_guidance(ctx, agent, scope);
    json j = {{"client", g.client_id},
              {"name", g.client_name},
              {"scope", skills::scope_name((agent && agent->global_only_mcp) ? skills::Scope::Global : scope)},
              {"config_path", g.display_path},
              {"cli_command", g.cli_command},
              {"snippet_format", g.snippet_format},
              {"snippet", g.snippet},
              {"project_trust_note", g.project_trust_note},
              {"platform_specific_path_note", g.platform_specific_path_note},
              {"local_path_note", g.local_path_note},
              {"restart_note", g.restart_note}};

    if (options().format() == OutputFormat::Json) {
        print_json(j);
        return;
    }

    std::cout << "Client: " << g.client_name << "\n";
    std::cout << "Config file: " << g.display_path << "\n";
    if (!g.cli_command.empty()) {
        std::cout << "\nRun in terminal:\n  " << g.cli_command << "\n";
        std::cout << "\nOr add this entry to " << g.display_path << ":\n";
    } else {
        std::cout << "\nAdd this entry to " << g.display_path << ":\n";
    }
    std::cout << g.snippet << "\n";
    if (g.project_trust_note)
        std::cout << "\nNote: Some clients prompt you to trust a project-scoped MCP server on first open.\n";
    if (g.platform_specific_path_note)
        std::cout << "Note: The bundled path is specific to this host OS/architecture. Install xo on PATH "
                     "for a cross-platform bare \"xo\" entry.\n";
    if (g.local_path_note)
        std::cout << "Note: This entry uses a machine-local absolute path; avoid committing it to a shared repo.\n";
    if (g.restart_note)
        std::cout << "Note: Restart the client unless hot reload is enabled; with dsh-hmr on, "
                     "the patch files are watched.\n";
}

void run_mcp_remove(const SkillArgs &args) {
    const skills::Context ctx = make_context(args.path, false);
    const auto scope = scopes_of(args.scope, ctx, false).front();
    const auto targets = targets_of(args, ctx, scope);
    json rows = json::array();
    bool partial_failure = false;
    for (const auto &t : targets) {
        mcp_config::ProbeResult mcp_res;
        std::string mcp_err;
        std::string mcp_note;
        if (t.agent->mcp_mode != skills::McpMode::Automatic) {
            mcp_res = mcp_config::probe(ctx, *t.agent, scope);
            mcp_note = "manual MCP config; remove the godot-xo entry manually";
        } else if (skills::mcp_scope_requires_global(*t.agent, scope)) {
            mcp_res = mcp_config::probe(ctx, *t.agent, scope);
            mcp_note = "skipped: MCP configuration is machine-wide; use --scope global";
        } else {
            try {
                mcp_res = mcp_config::unregister_server(ctx, *t.agent, scope);
            } catch (const std::exception &e) {
                mcp_res = mcp_config::probe(ctx, *t.agent, scope);
                mcp_err = e.what();
                partial_failure = true;
            }
        }
        rows.push_back(row_json(*t.agent, scope, t.state, mcp_res, mcp_err, mcp_note));
    }
    print_rows(rows);
    if (partial_failure)
        throw XoError("failed to remove MCP server entry for one or more agents", exit_code::Failure);
}

void add_common(CLI::App *cmd, std::string &path, std::string &scope) {
    cmd->add_option("--path", path, "Godot project directory. Defaults to the project of the working directory.");
    cmd->add_option("--scope", scope,
                    "project (the agent folder in the project) or global (the agent folder in your home folder). "
                    "Defaults to project in a Godot project, otherwise global.")
        ->check(CLI::IsMember({"project", "global"}));
}

} // namespace

void add_skill_commands(CLI::App &app) {
    auto *skill = add_local_command(app, "skill",
                                    "Install the godot-xo skill and MCP server configuration for coding agents.");
    skill->require_subcommand(1);

    std::string agent_help = "Agent:";
    for (const auto &a : skills::agents())
        agent_help += std::string(" ") + a.id;
    agent_help += ", or all. Give it more than one time for more agents.";

    auto list_args = std::make_shared<SkillArgs>();
    auto *list = skill->add_subcommand("list", "Show the skill and MCP server status for each agent and scope.");
    add_common(list, list_args->path, list_args->scope);
    list->callback([list_args] { run_list(*list_args); });

    auto install_args = std::make_shared<SkillArgs>();
    auto *install =
        skill->add_subcommand("install", "Install or update the skill (and register MCP when using mcp interface).");
    add_common(install, install_args->path, install_args->scope);
    install->add_option("--agent", install_args->agents, agent_help)->required();
    install->add_option("--interface", install_args->iface,
                        "Skill interface variant: mcp (Code-Mode MCP tools) or cli (shell commands). "
                        "Defaults to the currently installed interface, or mcp on a fresh install.")
        ->check(CLI::IsMember({"cli", "mcp"}));
    install->add_flag("--force", install_args->force,
                      "Replace a skill folder that has local changes, or the skill of a newer xo.");
    install->add_flag("--no-mcp-config", install_args->no_mcp_config,
                      "Do not modify the agent's MCP server configuration file.");
    install->callback([install_args] { run_install(*install_args); });

    auto remove_args = std::make_shared<SkillArgs>();
    auto *remove = skill->add_subcommand("remove", "Remove the skill (and any managed MCP server entry).");
    add_common(remove, remove_args->path, remove_args->scope);
    remove->add_option("--agent", remove_args->agents, agent_help)->required();
    remove->add_flag("--force", remove_args->force, "Delete a skill folder that has local changes.");
    remove->add_flag("--no-mcp-config", remove_args->no_mcp_config,
                     "Keep the agent's MCP server configuration file untouched.");
    remove->callback([remove_args] { run_remove(*remove_args); });

    auto setup_args = std::make_shared<McpSetupArgs>();
    auto *mcp_setup = skill->add_subcommand(
        "mcp-setup", "Print the MCP config path, CLI command, and snippet for a coding agent or other MCP client.");
    add_common(mcp_setup, setup_args->path, setup_args->scope);
    std::string setup_agent_help = "Agent:";
    for (const auto &a : skills::agents())
        setup_agent_help += std::string(" ") + a.id;
    setup_agent_help += ", or other (default: other).";
    mcp_setup->add_option("--agent", setup_args->agent, setup_agent_help);
    mcp_setup->callback([setup_args] { run_mcp_setup(*setup_args); });

    auto mcp_rm_args = std::make_shared<SkillArgs>();
    auto *mcp_remove =
        skill->add_subcommand("mcp-remove", "Remove a managed godot-xo MCP server entry without removing the skill.");
    add_common(mcp_remove, mcp_rm_args->path, mcp_rm_args->scope);
    mcp_remove->add_option("--agent", mcp_rm_args->agents, agent_help)->required();
    mcp_remove->callback([mcp_rm_args] { run_mcp_remove(*mcp_rm_args); });
}

} // namespace xo::cli
