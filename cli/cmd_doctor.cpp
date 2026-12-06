// doctor: checks each link from xo to a running editor (port of xo/xoCmdDoctor.swift).
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>

#include "commands.hpp"
#include "config.hpp"
#include "context.hpp"
#include "launch.hpp"
#include "mcp_config.hpp"
#include "paths.hpp"
#include "skills.hpp"

namespace fs = std::filesystem;

namespace xo::cli {

namespace {

struct Check {
    std::string name;
    std::string status; // ok, warning, error
    std::string detail;
};

void run_doctor(const std::string &path) {
    remember_cli_path();
    std::vector<Check> checks;
    int code = exit_code::Success;
    auto add = [&](std::string name, std::string status, std::string detail) {
        checks.push_back({std::move(name), std::move(status), std::move(detail)});
    };

    // Godot executable
    try {
        GodotCandidate g = require_godot("");
        add("godot", "ok", g.path + " (" + g.source + ", " + godot_version(g.path).value_or("?") + ")");
    } catch (const XoError &e) {
        add("godot", "error", e.what());
    }

    // Project root (excluded from addon_source_dir so a copied xo does not
    // report the target project's own addon as its source)
    std::optional<std::string> project;
    if (!path.empty())
        project = find_project_root(u8path(path));
    else
        project = find_project_root(fs::current_path());

    // Addon files shipped with xo
    const std::optional<fs::path> exclude_addon =
        project ? std::optional<fs::path>(u8path(*project) / "addons" / "xo") : std::nullopt;
    if (auto source = addon_source_dir(exclude_addon))
        add("addon_source", "ok", path_string(*source));
    else
        add("addon_source", "error", "the addon files are not next to the xo executable; set XO_ADDON_DIR");

    // Runtime directory
    std::string error;
    if (!registry::ensure_runtime_dir(&error)) {
        add("runtime_dir", "error", error);
        code = exit_code::DoctorRegistryProbeFailed;
    } else {
        const fs::path probe = registry::runtime_dir() / (".probe-" + std::to_string(registry::current_pid()));
        std::ofstream(probe) << "ok";
        std::error_code ec;
        if (fs::exists(probe, ec)) {
            fs::remove(probe, ec);
            add("runtime_dir", "ok", path_string(registry::runtime_dir()));
        } else {
            add("runtime_dir", "error", "cannot write to " + path_string(registry::runtime_dir()));
            code = exit_code::DoctorRegistryProbeFailed;
        }
    }

    // Stored shell-environment hints read by the Godot editor when launched from Finder/Dock.
    {
        const bool saved_on_path = stored_cli_on_path();
        const auto saved_overrides = stored_env_overrides();
        std::string detail = std::string("xo_on_path=") + (saved_on_path ? "true" : "false");
        if (!saved_overrides.empty()) {
            detail += ", overrides:";
            for (const auto &[k, v] : saved_overrides)
                detail += " " + k + "=" + path_string(v);
        } else {
            detail += ", overrides: none";
        }
        add("shell_env", "ok", detail);
    }

    // Project addon
    if (project) {
        try {
            AddonStatus s = addon_status(*project);
            if (!s.installed)
                add("project_addon", "warning", *project + ": addon not installed; run `xo addon install`");
            else if (!s.up_to_date)
                add("project_addon", "warning", *project + ": addon differs from the one shipped with xo");
            else
                add("project_addon", "ok", s.addon_path);
        } catch (const XoError &e) {
            add("project_addon", "error", e.what());
        }
    }

    // Agent skills: report installed copies that need an update.
    try {
        const skills::Context ctx = skill_context(project, true);
        int installed = 0;
        std::set<std::string> reported_mcp_checks;
        for (const auto &agent : skills::agents()) {
            for (auto scope : {skills::Scope::Project, skills::Scope::Global}) {
                const auto r = skills::probe(ctx, agent, scope);
                const std::string name = std::string("skill:") + agent.id + ":" + skills::scope_name(scope);
                const std::string fix = std::string("; run `xo skill install --agent ") + agent.id + " --scope " +
                                        skills::scope_name(scope) + "`";
                if (r.status != skills::Status::NotInstalled && r.status != skills::Status::ScopeUnavailable)
                    ++installed;
                // A changed skill gets no advice: an install deletes the changes.
                if (r.status == skills::Status::Outdated)
                    add(name, "warning", "the skill is from xo " + r.installed_version + fix);
                else if (r.status == skills::Status::ForOtherXo)
                    add(name, "warning", "the skill uses another xo (" + r.installed_xo_command + ")" + fix);

                // When a known xo MCP skill is installed, also report MCP server config issues
                // (deduplicating global-only MCP agents such as Hermes across scopes).
                if (skills::is_known_mcp_install(r)) {
                    const skills::Scope eff_scope = agent.global_only_mcp ? skills::Scope::Global : scope;
                    const std::string mname = std::string("mcp:") + agent.id + ":" + skills::scope_name(eff_scope);
                    if (!reported_mcp_checks.insert(mname).second)
                        continue;
                    const auto m = mcp_config::probe(ctx, agent, eff_scope);
                    const std::string mfix = std::string("; run `xo skill install --agent ") + agent.id + " --scope " +
                                             skills::scope_name(eff_scope) + "`";
                    if (m.status == mcp_config::Status::ParseError || m.status == mcp_config::Status::ProbeError) {
                        add(mname, "warning", "cannot read " + m.display_path + ": " + m.error);
                    } else if (m.status == mcp_config::Status::NotRegistered) {
                        add(mname, "warning", "MCP server not registered in " + m.display_path + mfix);
                    } else if (m.status == mcp_config::Status::RegisteredForOtherXo) {
                        add(mname, "warning", "MCP server in " + m.display_path + " uses " + m.command + mfix);
                    } else if (m.status == mcp_config::Status::RegisteredCustomForOtherXo ||
                               m.status == mcp_config::Status::ManualRegisteredForOtherXo) {
                        add(mname, "warning",
                            "custom MCP server entry in " + m.display_path + " uses " + m.command +
                                "; update it manually");
                    } else if (m.status == mcp_config::Status::ManualSetup &&
                               agent.mcp_mode == skills::McpMode::ManualProbeable) {
                        add(mname, "warning",
                            "MCP server not found in " + m.display_path + "; run `xo skill mcp-setup --agent " +
                                agent.id + " --scope " + skills::scope_name(eff_scope) + "`");
                    }
                }
            }
        }
        if (installed == 0)
            add("skills", "warning", "no coding agent has the godot-xo skill; run `xo skill install --agent <id>`");
    } catch (const std::exception &e) {
        add("skills", "error", e.what());
    }

    // Instances
    const auto instances = registry::list();
    add("instances", instances.empty() ? "warning" : "ok",
        std::to_string(instances.size()) + " running");
    for (const auto &d : instances) {
        try {
            RpcClient client;
            client.connect(d.endpoint, d.token, 5000);
            json info = client.call("ping", nullptr, 5000);
            add("instance:" + d.name, "ok",
                "ping ok, Godot " + info.value("godot_version", std::string("?")) + ", " + d.project_path);
        } catch (const RpcError &e) {
            add("instance:" + d.name, "error", std::string("ping failed: ") + e.what());
            if (code == exit_code::Success)
                code = exit_code::DoctorInstanceProbeFailed;
        }
    }

    bool has_error = false;
    json out = json::array();
    std::vector<Fields> rows;
    for (const auto &c : checks) {
        has_error = has_error || c.status == "error";
        json item = {{"check", c.name}, {"status", c.status}, {"detail", c.detail}};
        rows.push_back(fields_of(item, {"check", "status", "detail"}));
        out.push_back(std::move(item));
    }
    print_list(out, rows);
    if (code != exit_code::Success)
        throw XoError("doctor found problems", code);
    if (has_error)
        throw XoError("doctor found problems");
}

} // namespace

void add_doctor_command(CLI::App &app) {
    auto path = std::make_shared<std::string>();
    auto *doctor = add_local_command(app, "doctor", "Diagnose the Godot executable, addon, registry and instances.");
    doctor->add_option("--path", *path, "Project directory to check.");
    doctor->callback([path] { run_doctor(*path); });
}

} // namespace xo::cli
