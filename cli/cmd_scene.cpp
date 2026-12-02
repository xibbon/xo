// scene verbs (port of CommandsXo/xoCmdScene.swift).
#include <iostream>
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

std::string md(const std::string &s) {
    std::string out;
    for (char c : s)
        out += c == '|' ? std::string("\\|") : std::string(1, c);
    return out;
}

std::string text_of(const json &object, const char *key) {
    return object.is_object() && object.contains(key) ? field_text(object[key]) : "";
}

/// Prints `summary` as field rows, then each table as a header row and data rows.
void print_sections(const json &result, const Fields &summary,
                    const std::vector<std::pair<std::vector<std::string>, std::vector<std::vector<std::string>>>> &tables) {
    const OutputFormat format = options().format();
    if (format == OutputFormat::Json) {
        print_json(result);
        return;
    }
    const bool table = format == OutputFormat::Table;
    if (table) {
        for (const auto &f : summary)
            std::cout << f.first << "\t" << f.second << "\n";
    } else {
        std::cout << "| field | value |\n| --- | --- |\n";
        for (const auto &f : summary)
            std::cout << "| " << f.first << " | " << md(f.second) << " |\n";
    }
    for (const auto &[header, rows] : tables) {
        if (rows.empty())
            continue;
        std::cout << "\n";
        if (table) {
            for (std::size_t i = 0; i < header.size(); ++i)
                std::cout << (i ? "\t" : "") << header[i];
            std::cout << "\n";
            for (const auto &row : rows) {
                for (std::size_t i = 0; i < row.size(); ++i)
                    std::cout << (i ? "\t" : "") << row[i];
                std::cout << "\n";
            }
        } else {
            std::cout << "|";
            for (const auto &h : header)
                std::cout << " " << h << " |";
            std::cout << "\n|";
            for (std::size_t i = 0; i < header.size(); ++i)
                std::cout << " --- |";
            std::cout << "\n";
            for (const auto &row : rows) {
                std::cout << "|";
                for (const auto &cell : row)
                    std::cout << " " << md(cell) << " |";
                std::cout << "\n";
            }
        }
    }
}

void print_current(const json &r) {
    const json root = r.value("root_node", json::object());
    print_object(r, {{"file_path", text_of(r, "file_path")},
                     {"root_name", text_of(root, "name")},
                     {"root_type", text_of(root, "type")},
                     {"root_path", text_of(root, "path")},
                     {"root_script_path", text_of(root, "script_path")},
                     {"root_script_class_name", text_of(root, "script_class_name")},
                     {"root_child_count", text_of(root, "child_count")}});
}

void print_current_name(const json &r) { print_object(r, fields_of(r, {"current_scene"})); }

void print_scene_list(const json &r) {
    std::vector<std::vector<std::string>> rows;
    for (const auto &s : r.value("scenes", json::array()))
        rows.push_back({text_of(s, "path"), text_of(s, "is_open"), text_of(s, "is_current"), text_of(s, "is_saved")});
    print_sections(r, fields_of(r, {"current_scene"}), {{{"path", "open", "current", "saved"}, rows}});
}

void print_state(const json &r) {
    std::vector<std::vector<std::string>> scenes, history;
    for (const auto &s : r.value("scenes", json::array()))
        scenes.push_back({text_of(s, "path"), text_of(s, "title"), text_of(s, "is_current"), text_of(s, "unsaved"),
                          text_of(s, "has_undo_history"), text_of(s, "modified_time")});
    for (const auto &h : r.value("history", json::array()))
        history.push_back({text_of(h, "index"), text_of(h, "name"), text_of(h, "history_id"), text_of(h, "is_global"),
                           text_of(h, "is_current")});
    print_sections(r,
                   fields_of(r, {"path", "title", "unsaved", "undo_available", "redo_available", "undo_count",
                                 "redo_count", "next_undo_action", "next_redo_action"}),
                   {{{"path", "title", "current", "unsaved", "has_undo_history", "modified_time"}, scenes},
                    {{"index", "name", "history_id", "global", "current"}, history}});
}

void flatten_tree(const json &node, int depth, std::vector<std::vector<std::string>> &rows) {
    rows.push_back({text_of(node, "path"), std::string(static_cast<std::size_t>(depth) * 2, ' ') + text_of(node, "name"),
                    text_of(node, "type"), std::to_string(depth), text_of(node, "script_path")});
    for (const auto &child : node.value("children", json::array()))
        flatten_tree(child, depth + 1, rows);
}

void render_tree(const json &node, const std::string &prefix, bool is_last, bool is_root) {
    std::string line = prefix + (is_root ? "" : (is_last ? "└─ " : "├─ ")) + text_of(node, "name") + " (" +
                       text_of(node, "type") + ") [" + text_of(node, "path") + "]";
    const std::string script = text_of(node, "script_path");
    if (!script.empty())
        line += " script=" + script;
    std::cout << line << "\n";
    const json children = node.value("children", json::array());
    for (std::size_t i = 0; i < children.size(); ++i) {
        const std::string child_prefix = is_root ? "" : prefix + (is_last ? "   " : "│  ");
        render_tree(children[i], child_prefix, i + 1 == children.size(), false);
    }
}

void print_tree(const json &r) {
    const OutputFormat format = options().format();
    if (format == OutputFormat::Json) {
        print_json(r);
        return;
    }
    if (format == OutputFormat::Table) {
        std::cout << "path\tname\ttype\tdepth\tscript_path\n";
        if (r.contains("root_node")) {
            std::vector<std::vector<std::string>> rows;
            flatten_tree(r["root_node"], 0, rows);
            for (const auto &row : rows)
                std::cout << row[0] << "\t" << row[1] << "\t" << row[2] << "\t" << row[3] << "\t" << row[4] << "\n";
        }
        return;
    }
    auto or_infinity = [&](const char *key) { return r.contains(key) ? text_of(r, key) : std::string("infinity"); };
    std::cout << "| field | value |\n| --- | --- |\n";
    std::cout << "| file_path | " << md(text_of(r, "file_path")) << " |\n";
    std::cout << "| total_node_count | " << text_of(r, "total_node_count") << " |\n";
    std::cout << "| returned_node_count | " << text_of(r, "returned_node_count") << " |\n";
    std::cout << "| offset | " << text_of(r, "offset") << " |\n";
    std::cout << "| limit | " << or_infinity("limit") << " |\n";
    std::cout << "| depth | " << or_infinity("depth") << " |\n\n```text\n";
    if (r.contains("root_node"))
        render_tree(r["root_node"], "", true, true);
    else
        std::cout << "<empty>\n";
    std::cout << "```\n";
}

} // namespace

void add_scene_commands(CLI::App &app) {
    auto *scene = app.add_subcommand("scene", "Scene-related commands.");
    scene->require_subcommand(1);

    scene->add_subcommand("current", "Show the current scene.")->alias("get")->callback([] {
        print_current_name(call<proto::method::sceneCurrent>({}));
    });

    auto list_req = std::make_shared<proto::SceneListRequest>();
    scene->add_subcommand("list", "List open scenes, or all scenes in the project.")
        ->callback([list_req] { print_scene_list(call<proto::method::sceneList>(*list_req)); })
        ->add_flag("--all", list_req->all, "List all scenes in the project, even if they are not currently open.");

    auto state_req = std::make_shared<proto::SceneStateRequest>();
    auto *state = scene->add_subcommand("state", "Show unsaved and undo state for the current scene.");
    state->footer("Reports whether the current scene has unsaved changes, whether undo and redo are available, how "
                  "deep each stack is, and which action each would apply next.\n\nWith --all, adds a row for every "
                  "open scene tab, including untitled ones, and the undo history stack of the current scene.");
    state->add_flag("--all", state_req->all, "Also list every open scene and the full undo history.");
    state->callback([state_req] { print_state(call<proto::method::sceneState>(*state_req)); });

    auto activate_req = std::make_shared<proto::SceneActivateRequest>();
    auto *activate = scene->add_subcommand("activate", "Activate a scene in the editor, opening it if needed.");
    activate->alias("open");
    activate->add_option("path", activate_req->path, "Scene path to activate (for example res://main.tscn).")->required();
    activate->callback([activate_req] { print_current_name(call<proto::method::sceneActivate>(*activate_req)); });

    struct CloseArgs {
        std::string path;
        bool save = false;
        bool discard = false;
    };
    auto ca = std::make_shared<CloseArgs>();
    auto *close = scene->add_subcommand("close", "Close an open scene without deleting its file.");
    close->footer("Closes the current scene by default. Give a res:// path to close another open scene. Unsaved "
                  "changes stop the command unless --save or --discard is given. A scene with no save path cannot "
                  "use --save; save it first with `xo scene save-as`.");
    close->add_option("path", ca->path, "Open scene path to close. Omit to close the current scene.");
    close->add_flag("--save", ca->save, "Save unsaved changes before closing.");
    close->add_flag("--discard", ca->discard, "Discard unsaved changes before closing.");
    close->callback([ca] {
        if (ca->save && ca->discard)
            throw XoError("--save and --discard cannot be used together", exit_code::Usage);
        proto::SceneCloseRequest req;
        if (!ca->path.empty())
            req.path = ca->path;
        req.save = ca->save;
        req.discard = ca->discard;
        json r = call<proto::method::sceneClose>(req);
        print_object(r, fields_of(r, {"closed_scene", "current_scene", "saved_changes"}));
    });

    struct ReloadArgs {
        std::string path;
        std::string script;
        bool force = false;
    };
    auto ra = std::make_shared<ReloadArgs>();
    auto *reload = scene->add_subcommand("reload", "Reload a scene from disk, discarding the in-memory copy.");
    reload->add_option("path", ra->path, "Scene path; defaults to the current scene.");
    reload->add_option("--script", ra->script,
                       "Reload every open, saved scene that uses this script (skips unsaved scenes).");
    reload->add_flag("--force", ra->force, "Discard unsaved changes.");
    reload->callback([ra] {
        if (!ra->path.empty() && !ra->script.empty())
            throw XoError("Provide either a scene path or --script, not both", exit_code::Usage);
        proto::SceneReloadRequest req;
        if (!ra->path.empty())
            req.path = ra->path;
        if (!ra->script.empty())
            req.script = ra->script;
        req.force = ra->force;
        print_current_name(call<proto::method::sceneReload>(req));
    });

    struct TreeArgs {
        std::optional<std::int64_t> depth;
        std::int64_t offset = 0;
        std::optional<std::int64_t> limit;
        bool authored = false;
        bool layout = false;
    };
    auto ta = std::make_shared<TreeArgs>();
    auto *tree = scene->add_subcommand("tree", "Show the current scene tree.");
    tree->add_option("--depth", ta->depth, "Maximum walk depth. Omit for no depth limit.");
    tree->add_option("--offset", ta->offset, "Number of walked nodes to skip before returning nodes.")
        ->capture_default_str();
    tree->add_option("--limit", ta->limit, "Maximum number of walked nodes to return. Omit for no limit.");
    tree->add_flag("--authored", ta->authored, "Only nodes saved in this scene (skip internal and unowned nodes).");
    tree->add_flag("--layout", ta->layout, "Include Control layout rectangles, anchors, offsets, and size flags.");
    tree->callback([ta] {
        if (ta->depth && *ta->depth < 0)
            throw XoError("--depth must be 0 or greater", exit_code::Usage);
        if (ta->offset < 0)
            throw XoError("--offset must be 0 or greater", exit_code::Usage);
        if (ta->limit && *ta->limit < 0)
            throw XoError("--limit must be 0 or greater", exit_code::Usage);
        proto::SceneTreeRequest req;
        req.depth = ta->depth;
        req.offset = ta->offset;
        req.limit = ta->limit;
        if (ta->authored)
            req.authored = true;
        if (ta->layout)
            req.layout = true;
        print_tree(call<proto::method::sceneTree>(req));
    });

    scene->add_subcommand("save", "Save the current scene.")->callback([] {
        print_current(call<proto::method::sceneSave>({}));
    });

    auto create_req = std::make_shared<proto::SceneCreateRequest>();
    create_req->root_type = "Node3D";
    create_req->unsaved = false;
    auto create_unsaved = std::make_shared<bool>(false);
    auto *create = scene->add_subcommand("create", "Create a new scene, writing it to disk unless --unsaved is given.");
    create->alias("new");
    create->footer("This is the new-scene command; `xo scene new` is an alias for it.\n\nBy default the scene file is "
                   "written immediately, so --path is required. With --unsaved the scene stays in the editor only, "
                   "like the New Scene dialog: a new tab with unsaved changes and nothing on disk. --path is then "
                   "optional, and if given it is kept for a later `xo scene save` and not written now.");
    create->add_option("--path", create_req->path, "Path where the new scene should be created. Optional with --unsaved.");
    create->add_option("--root-type", create_req->root_type,
                       "Root node type: 2d, 3d, ui, none, or any node class such as Node2D. Defaults to Node3D.");
    create->add_option("--root-name", create_req->root_name,
                       "Optional root node name. Defaults to the engine-provided node name.");
    create->add_flag("--unsaved", *create_unsaved, "Keep the scene in the editor only. Nothing is written to disk.");
    create->callback([create_req, create_unsaved] {
        if (!*create_unsaved && create_req->path.find_first_not_of(" \t\r\n") == std::string::npos)
            throw XoError("--path is required unless --unsaved is given", exit_code::Usage);
        create_req->unsaved = *create_unsaved;
        json r = call<proto::method::sceneCreate>(*create_req);
        const json root = r.value("root_node", json::object());
        print_object(r, {{"file_path", text_of(r, "file_path")},
                         {"unsaved", text_of(r, "unsaved")},
                         {"root_name", text_of(root, "name")},
                         {"root_type", text_of(root, "type")},
                         {"root_path", text_of(root, "path")}});
    });

    auto save_as_req = std::make_shared<proto::SceneSaveAsRequest>();
    auto *save_as = scene->add_subcommand("save-as", "Save the current scene to a new path.");
    save_as->add_option("--path", save_as_req->path, "New file path for the current scene.")->required();
    save_as->callback([save_as_req] { print_current(call<proto::method::sceneSaveAs>(*save_as_req)); });

    struct ExtractArgs {
        std::string node_path;
        std::string path;
        bool replace = false;
        bool copy_only = false;
    };
    auto ea = std::make_shared<ExtractArgs>();
    auto *extract = scene->add_subcommand("extract", "Save a node subtree as a reusable scene.");
    extract->add_option("node-path", ea->node_path, "Path of the node to extract, such as /Ship/Truss.")->required();
    extract->add_option("--path", ea->path, "New res:// scene file path.")->required();
    extract->add_flag("--replace", ea->replace,
                      "Replace the source node with an instance of the new scene. This is the default.");
    extract->add_flag("--copy-only", ea->copy_only, "Save the new scene and keep the source node in place.");
    extract->callback([ea] {
        if (ea->replace && ea->copy_only)
            throw XoError("--replace and --copy-only cannot be used together", exit_code::Usage);
        proto::SceneExtractRequest req;
        req.node_path = ea->node_path;
        req.path = ea->path;
        req.replace = ea->replace || !ea->copy_only;
        json r = call<proto::method::sceneExtract>(req);
        print_object(r, fields_of(r, {"node_path", "path", "replaced"}));
    });

    auto delete_req = std::make_shared<proto::SceneDeleteRequest>();
    auto *del = scene->add_subcommand("delete", "Delete a scene file from the project.");
    del->add_option("path", delete_req->path, "Scene path to delete, such as res://old.tscn.")->required();
    del->callback([delete_req] {
        json r = call<proto::method::sceneDelete>(*delete_req);
        print_object(r, fields_of(r, {"path", "new_path"}));
    });

    auto rename_req = std::make_shared<proto::SceneRenameRequest>();
    auto *rename = scene->add_subcommand("rename", "Rename or move a scene file in the project.");
    rename->add_option("path", rename_req->path, "Existing scene path, such as res://old.tscn.")->required();
    rename->add_option("new-path", rename_req->new_path, "New scene path, such as res://new.tscn.")->required();
    rename->callback([rename_req] {
        json r = call<proto::method::sceneRename>(*rename_req);
        print_object(r, fields_of(r, {"path", "new_path"}));
    });
}

} // namespace xo::cli
