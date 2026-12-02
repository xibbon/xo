// launch, godot and addon (port of xo/xoCmdLaunch.swift, xoCmdDefaultApp.swift).
#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>

#include "commands.hpp"
#include "context.hpp"
#include "launch.hpp"
#include "paths.hpp"

namespace fs = std::filesystem;

namespace xo::cli {

namespace {

struct LaunchArgs {
    std::string path;
    std::string name;
    std::string godot;
    bool headless = false;
    bool install_addon = false;
    bool new_instance = false;
    int wait_timeout = 120;
    std::vector<std::string> extra;
};

std::string project_from(const std::string &path) {
    if (!path.empty()) {
        auto root = find_project_root(u8path(path));
        if (!root || normalize_path(*root) != normalize_path(path))
            throw XoError("'" + path + "' is not a Godot project directory (no project.godot)");
        return *root;
    }
    if (auto root = find_project_root(fs::current_path()))
        return *root;
    throw XoError("no project: pass --path or run xo inside a Godot project directory", exit_code::Usage);
}

json wait_for_instance(const std::string &name, std::int64_t pid, int timeout_s, const std::string &log_file) {
    const auto start = std::chrono::steady_clock::now();
    auto next_notice = start + std::chrono::seconds(10);
    while (true) {
        if (auto d = registry::find(name)) {
            // Another editor that started at the same time can take the name.
            // Then our editor runs without xo, so do not report the other one.
            // Not on Windows: a shim (for example Scoop) starts Godot as a
            // child process, so the pids do not match.
#ifndef _WIN32
            if (d->pid != pid) {
                throw XoError("another editor (pid " + std::to_string(d->pid) + ") took the name " + name +
                              ". Godot (pid " + std::to_string(pid) +
                              ") is running without xo; close it and run xo launch again, or pass --name");
            }
#endif
            try {
                RpcClient client;
                client.connect(d->endpoint, d->token, 5000);
                return client.call("ping", nullptr, 5000);
            } catch (const RpcError &e) {
                verbose(std::string("xo: ping failed, retrying: ") + e.what());
            }
        }
        if (!child_running(pid)) {
            throw XoError("Godot exited before the xo extension started. Last lines of " + log_file + ":\n" +
                          tail_file(log_file, 20));
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - start > std::chrono::seconds(timeout_s)) {
            throw XoError("timed out after " + std::to_string(timeout_s) + " s waiting for " + name +
                          ". Godot is still running (pid " + std::to_string(pid) + "); see " + log_file);
        }
        if (now > next_notice) {
            diag("xo: waiting for " + name + " (" +
                 std::to_string(std::chrono::duration_cast<std::chrono::seconds>(now - start).count()) + " s)...");
            next_notice = now + std::chrono::seconds(10);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
}

void run_launch(const LaunchArgs &args) {
    const std::string project = project_from(args.path);

    if (!args.new_instance) {
        for (const auto &d : registry::list()) {
            if (d.launch_kind != "run" && normalize_path(d.project_path) == project) {
                diag("xo: " + d.name + " already has this project open; pass --new-instance to start another");
                json info = instance_info_json(d);
                print_object(info, instance_fields(info));
                return;
            }
        }
    }

    const GodotCandidate godot = require_godot(args.godot);
    remember_cli_path();

    AddonStatus addon = addon_status(project);
    if (!addon.installed || (!addon.up_to_date && args.install_addon)) {
        if (!args.install_addon && !addon.installed)
            throw XoError("the xo addon is not installed in " + project +
                              ".\nRun `xo addon install --path " + project + "` or pass --install-addon.",
                          exit_code::AddonNotInstalled);
        addon = install_addon(project);
        diag("xo: installed the addon in " + addon.addon_path);
    } else if (!addon.up_to_date && !addon.source_path.empty()) {
        diag("xo: warning: the addon in this project differs from the one shipped with xo; run `xo addon install`");
    }

    std::string error;
    if (!registry::ensure_runtime_dir(&error))
        throw XoError(error);
    const std::string name = args.name.empty() ? registry::next_free_name() : args.name;
    if (!args.name.empty() && registry::find(name))
        throw XoError("instance name '" + name + "' is already in use");

    std::vector<std::string> godot_args = {"--path", project, "--editor"};
    if (args.headless)
        godot_args.push_back("--headless");
    godot_args.insert(godot_args.end(), args.extra.begin(), args.extra.end());

    const std::string log_file = path_string(registry::log_path(name));
    verbose("xo: starting " + godot.path + " for " + project + " as " + name);
    SpawnResult spawned = spawn_detached(godot.path, godot_args,
                                         {{"XO_INSTANCE_NAME", name}, {"XO_LAUNCH_KIND", "editor"}}, log_file);
    if (spawned.pid == 0)
        throw XoError("cannot start Godot: " + spawned.error);

    json info = wait_for_instance(name, spawned.pid, args.wait_timeout, log_file);
    diag("Launched " + name);
    print_object(info, instance_fields(info));
}

} // namespace

void add_launch_commands(CLI::App &app) {
    // launch
    auto la = std::make_shared<LaunchArgs>();
    auto *launch = add_local_command(app, "launch", "Start a Godot editor for a project and wait until xo can reach it.");
    launch->add_option("--path", la->path, "Project directory. Defaults to the project that contains the working directory.");
    launch->add_option("--name", la->name, "Instance name. Defaults to the next free godot-N.");
    launch->add_option("--godot", la->godot, "Godot executable to use.");
    launch->add_flag("--headless", la->headless, "Run the editor without a window (CI and automation).");
    launch->add_flag("--install-addon", la->install_addon, "Install or update the xo addon in the project first.");
    launch->add_flag("--new-instance", la->new_instance, "Start another editor even if one has the project open.");
    launch->add_option("--wait-timeout", la->wait_timeout, "Seconds to wait for the editor (default 120).");
    launch->add_option("extra", la->extra, "Extra Godot arguments, after --.");
    launch->callback([la] { run_launch(*la); });

    // godot
    auto *godot = add_local_command(app, "godot", "Show or choose the Godot executable that xo launches.");
    godot->require_subcommand(1);
    godot->add_subcommand("show", "Show the Godot executable xo would use.")->callback([] {
        GodotCandidate c = require_godot("");
        const std::string version = godot_version(c.path).value_or("");
        json out = {{"path", c.path}, {"source", c.source}, {"version", version}};
        print_object(out, fields_of(out, {"path", "source", "version"}));
    });
    auto set_path = std::make_shared<std::string>();
    auto *set = godot->add_subcommand("set", "Store the Godot executable to use.");
    set->add_option("path", *set_path, "Path to the Godot executable.")->required();
    set->callback([set_path] {
        const std::string path = normalize_path(*set_path);
        auto version = godot_version(path);
        if (!version)
            throw XoError("'" + path + "' does not run as a Godot executable", exit_code::GodotNotFound);
        auto [major, minor] = parse_version(*version);
        if (major < 4 || (major == 4 && minor < 4))
            throw XoError("Godot " + *version + " is older than 4.4", exit_code::GodotNotFound);
        json config = load_config_for_change();
        config["godot"] = path;
        save_config(config);
        json out = {{"path", path}, {"source", "config"}, {"version", *version}};
        print_object(out, fields_of(out, {"path", "source", "version"}));
    });
    godot->add_subcommand("clear", "Forget the stored Godot executable.")->callback([] {
        json config = load_config_for_change();
        config.erase("godot");
        save_config(config);
        json out = {{"cleared", true}};
        print_object(out, fields_of(out, {"cleared"}));
    });
    godot->add_subcommand("list", "List the Godot executables xo can find.")->callback([] {
        json out = json::array();
        std::vector<Fields> rows;
        for (const auto &c : godot_candidates("")) {
            json item = {{"path", c.path}, {"source", c.source}, {"version", godot_version(c.path).value_or("")}};
            rows.push_back(fields_of(item, {"path", "source", "version"}));
            out.push_back(std::move(item));
        }
        print_list(out, rows);
    });

    // addon
    auto addon_path = std::make_shared<std::string>();
    auto *addon = add_local_command(app, "addon", "Install, check or remove the xo addon in a project.");
    addon->require_subcommand(1);
    auto addon_json = [](const AddonStatus &s) {
        return json{{"project_path", s.project_path},
                    {"addon_path", s.addon_path},
                    {"installed", s.installed},
                    {"up_to_date", s.up_to_date},
                    {"source_path", s.source_path}};
    };
    auto print_status = [addon_json](const AddonStatus &s) {
        json out = addon_json(s);
        print_object(out, fields_of(out, {"project_path", "addon_path", "installed", "up_to_date", "source_path"}));
    };
    auto project_or_cwd = [addon_path] { return project_from(*addon_path); };

    auto *install = addon->add_subcommand("install", "Copy the addon into the project's addons/xo directory.");
    install->add_option("--path", *addon_path, "Project directory.");
    install->callback([=] { print_status(install_addon(project_or_cwd())); });

    auto *status = addon->add_subcommand("status", "Report whether the project has a current copy of the addon.");
    status->add_option("--path", *addon_path, "Project directory.");
    status->callback([=] { print_status(addon_status(project_or_cwd())); });

    auto *remove = addon->add_subcommand("remove", "Delete the project's addons/xo directory.");
    remove->add_option("--path", *addon_path, "Project directory.");
    remove->callback([=] {
        const std::string project = project_or_cwd();
        remove_addon(project);
        print_status(addon_status(project));
    });
}

} // namespace xo::cli
