// skill: installs the godot-xo agent skill for coding agents (port of the
// Xogot "External Agents" settings page, XogotUI/Sources/AITools).
#include <algorithm>
#include <filesystem>
#include <memory>

#include "commands.hpp"
#include "context.hpp"
#include "launch.hpp"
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
};

skills::Context make_context(const std::string &path, bool need_source, const std::string &iface = "") {
    std::optional<std::string> project;
    if (!path.empty()) {
        project = find_project_root(u8path(path));
        if (!project)
            throw XoError("'" + path + "' is not in a Godot project (no project.godot)", exit_code::Usage);
    } else {
        project = find_project_root(fs::current_path());
    }
    skills::Context ctx = skill_context(project, need_source);
    if (!iface.empty()) {
        if (auto parsed = skills::parse_interface(iface))
            ctx.desired_interface = *parsed;
    }
    return ctx;
}

std::vector<skills::Scope> scopes_of(const SkillArgs &args, const skills::Context &ctx, bool both_by_default) {
    if (!args.scope.empty())
        return {*skills::parse_scope(args.scope)};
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

json row_json(const skills::Agent &agent, skills::Scope scope, const skills::ProbeResult &r) {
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
    return json{{"agent", agent.id},
                {"name", agent.name},
                {"scope", skills::scope_name(scope)},
                {"status", skills::status_name(r.status)},
                {"path", r.directory.empty() ? "" : path_string(r.directory)},
                {"version", r.installed_version},
                {"interface", skills::interface_name(r.installed_interface)},
                {"detail", detail}};
}

void print_rows(const json &rows) {
    std::vector<Fields> fields;
    for (const auto &r : rows)
        fields.push_back(fields_of(r, {"agent", "scope", "status", "path", "detail"}));
    print_list(rows, fields);
}

void run_list(const SkillArgs &args) {
    const skills::Context ctx = make_context(args.path, true, args.iface);
    json rows = json::array();
    for (const auto &agent : skills::agents()) {
        for (auto scope : scopes_of(args, ctx, true))
            rows.push_back(row_json(agent, scope, skills::probe(ctx, agent, scope)));
    }
    print_rows(rows);
}

void run_install(const SkillArgs &args) {
    const skills::Context ctx = make_context(args.path, true, args.iface);
    const auto scope = scopes_of(args, ctx, false).front();
    // Check every target first, so a refusal does not leave half the agents
    // updated.
    const auto targets = targets_of(args, ctx, scope);
    if (!args.force) {
        for (const auto &t : targets) {
            if (t.state.status == skills::Status::Modified)
                throw XoError(path_string(t.state.directory) +
                              " has changes that xo did not make, and an install deletes them. "
                              "Pass --force to replace the folder.");
            if (t.state.status == skills::Status::Newer)
                throw XoError(path_string(t.state.directory) + " has the skill of a newer xo (" +
                              t.state.installed_version + "). Pass --force to replace it with the skill of xo " +
                              XO_VERSION + ".");
        }
    }
    json rows = json::array();
    for (const auto &t : targets) {
        try {
            rows.push_back(row_json(*t.agent, scope, skills::install(ctx, *t.agent, scope)));
        } catch (const skills::SkillError &e) {
            throw XoError(std::string(t.agent->id) + ": " + e.what());
        }
    }
    print_rows(rows);
}

void run_remove(const SkillArgs &args) {
    const skills::Context ctx = make_context(args.path, false);
    const auto scope = scopes_of(args, ctx, false).front();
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
    for (const auto &t : targets) {
        if (t.state.status == skills::Status::NotInstalled && all)
            continue;
        try {
            skills::remove(ctx, *t.agent, scope);
        } catch (const skills::SkillError &e) {
            throw XoError(std::string(t.agent->id) + ": " + e.what());
        }
        rows.push_back(row_json(*t.agent, scope, skills::probe(ctx, *t.agent, scope)));
    }
    print_rows(rows);
}

void add_common(CLI::App *cmd, const std::shared_ptr<SkillArgs> &args) {
    cmd->add_option("--path", args->path, "Godot project directory. Defaults to the project of the working directory.");
    cmd->add_option("--scope", args->scope,
                    "project (the agent folder in the project) or global (the agent folder in your home folder). "
                    "Defaults to project in a Godot project, otherwise global.")
        ->check(CLI::IsMember({"project", "global"}));
}

} // namespace

void add_skill_commands(CLI::App &app) {
    auto *skill = add_local_command(app, "skill",
                                    "Install the godot-xo skill for coding agents (Claude Code, Codex, Cursor and others).");
    skill->require_subcommand(1);

    std::string agent_help = "Agent:";
    for (const auto &a : skills::agents())
        agent_help += std::string(" ") + a.id;
    agent_help += ", or all. Give it more than one time for more agents.";

    auto list_args = std::make_shared<SkillArgs>();
    auto *list = skill->add_subcommand("list", "Show the skill status for each agent and scope.");
    add_common(list, list_args);
    list->callback([list_args] { run_list(*list_args); });

    auto install_args = std::make_shared<SkillArgs>();
    auto *install = skill->add_subcommand("install", "Install or update the skill for one or more agents.");
    add_common(install, install_args);
    install->add_option("--agent", install_args->agents, agent_help)->required();
    install->add_option("--interface", install_args->iface,
                        "Skill interface variant: cli (shell commands) or mcp (Code-Mode MCP tools). "
                        "Defaults to the currently installed interface, or cli on a fresh install.")
        ->check(CLI::IsMember({"cli", "mcp"}));
    install->add_flag("--force", install_args->force,
                      "Replace a skill folder that has local changes, or the skill of a newer xo.");
    install->callback([install_args] { run_install(*install_args); });

    auto remove_args = std::make_shared<SkillArgs>();
    auto *remove = skill->add_subcommand("remove", "Remove the skill for one or more agents.");
    add_common(remove, remove_args);
    remove->add_option("--agent", remove_args->agents, agent_help)->required();
    remove->add_flag("--force", remove_args->force, "Delete a skill folder that has local changes.");
    remove->callback([remove_args] { run_remove(*remove_args); });
}

} // namespace xo::cli
