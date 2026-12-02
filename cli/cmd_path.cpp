// path verbs (port of CommandsXo/xoCmdPath.swift).
#include <memory>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

void add_path_commands(CLI::App &app) {
    auto *path = app.add_subcommand("path", "Map Godot paths to local file system paths.");
    path->require_subcommand(1);
    auto godot_path = std::make_shared<std::string>();
    auto *resolve = path->add_subcommand("resolve", "Resolve a Godot path to a local file system path.");
    resolve->add_option("godot-path", *godot_path, "Godot path such as res://foo.gd or user://logs/output.txt.")
        ->required();
    resolve->callback([godot_path] {
        proto::PathResolveRequest req;
        req.path = *godot_path;
        json result = call<proto::method::pathResolve>(req);
        print_object(result, fields_of(result, {"path", "resolved_path"}));
    });
}

} // namespace xo::cli
