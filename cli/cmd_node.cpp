// node verbs (port of CommandsXo/xoCmdNode.swift).
#include <iostream>
#include <memory>
#include <optional>
#include <regex>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

// ---------------------------------------------------------------------------
// Output

const std::vector<std::string> kSceneNodeFields = {"path",        "name",            "type",       "groups",
                                                   "child_count", "scene_file_path", "script_path"};
const std::vector<std::string> kNodeResultFields = {"path", "name", "type", "scene_file_path"};
const std::vector<std::string> kPropertySetFields = {"node_path", "property_name", "value"};
const std::vector<std::string> kTransformFields = {"path", "name", "type"};

std::string joined(const json &values, const std::string &separator) {
    std::string out;
    if (!values.is_array())
        return out;
    for (const auto &v : values)
        out += (out.empty() ? "" : separator) + (v.is_string() ? v.get<std::string>() : v.dump());
    return out;
}

/// Table fields of an object. List values are joined with ",", the same as
/// the Swift xoOutputFields.
Fields fields_joined(const json &object, const std::vector<std::string> &keys, const std::string &separator = ",") {
    Fields out;
    for (const auto &key : keys) {
        const json v = object.is_object() && object.contains(key) ? object[key] : json(nullptr);
        out.emplace_back(key, v.is_array() ? joined(v, separator) : field_text(v));
    }
    return out;
}

void print_nodes(const json &nodes) {
    std::vector<Fields> rows;
    for (const auto &n : nodes)
        rows.push_back(fields_joined(n, kSceneNodeFields));
    print_list(nodes, rows);
}

std::string md(const std::string &s) {
    std::string out;
    for (char c : s)
        out += c == '|' ? std::string("\\|") : std::string(1, c);
    return out;
}

/// A node_path row, then a table of the properties (printNodePropertyList
/// and printNodeProperties in the Swift CLI).
void print_properties(const json &result, const std::vector<std::string> &columns) {
    const OutputFormat format = options().format();
    if (format == OutputFormat::Json) {
        print_json(result);
        return;
    }
    const json properties = result.value("properties", json::array());
    const std::string node_path = result.value("node_path", "");
    if (format == OutputFormat::Table) {
        std::cout << "node_path\t" << node_path << "\n";
        if (properties.empty())
            return;
        std::cout << "\n";
        for (std::size_t i = 0; i < columns.size(); ++i)
            std::cout << (i ? "\t" : "") << columns[i];
        std::cout << "\n";
        for (const auto &p : properties) {
            for (std::size_t i = 0; i < columns.size(); ++i)
                std::cout << (i ? "\t" : "") << field_text(p.value(columns[i], json(nullptr)));
            std::cout << "\n";
        }
        return;
    }
    std::cout << "| field | value |\n| --- | --- |\n| node_path | " << md(node_path) << " |\n";
    if (properties.empty())
        return;
    std::cout << "\n|";
    for (const auto &c : columns)
        std::cout << " " << c << " |";
    std::cout << "\n|";
    for (std::size_t i = 0; i < columns.size(); ++i)
        std::cout << " --- |";
    std::cout << "\n";
    for (const auto &p : properties) {
        std::cout << "|";
        for (const auto &c : columns)
            std::cout << " " << md(field_text(p.value(c, json(nullptr)))) << " |";
        std::cout << "\n";
    }
}

// ---------------------------------------------------------------------------
// Scene tree helpers (the verbs that read the tree on the client side)

std::vector<std::string> parse_csv(const std::optional<std::string> &raw) {
    std::vector<std::string> out;
    if (!raw)
        return out;
    std::size_t start = 0;
    while (start <= raw->size()) {
        const std::size_t comma = raw->find(',', start);
        std::string part = raw->substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const auto b = part.find_first_not_of(" \t\r\n");
        const auto e = part.find_last_not_of(" \t\r\n");
        if (b != std::string::npos)
            out.push_back(part.substr(b, e - b + 1));
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return out;
}

json fetch_full_scene_tree() {
    proto::SceneTreeRequest req;
    return call<proto::method::sceneTree>(req);
}

/// A node without its children, as one row of a flat list.
json flat(const json &node) {
    json row = node;
    row.erase("children");
    return row;
}

void flatten(const json &node, json &rows) {
    if (!node.is_object())
        return;
    rows.push_back(flat(node));
    for (const auto &child : node.value("children", json::array()))
        flatten(child, rows);
}

const json *find_node(const std::string &path, const json &node) {
    if (!node.is_object())
        return nullptr;
    if (node.value("path", "") == path)
        return &node;
    if (node.contains("children")) {
        for (const auto &child : node["children"]) {
            if (const json *found = find_node(path, child))
                return found;
        }
    }
    return nullptr;
}

json current_groups(const std::string &path) {
    const json tree = fetch_full_scene_tree();
    const json root = tree.value("root_node", json(nullptr));
    const json *node = find_node(path, root);
    if (node == nullptr)
        throw XoError("Could not resolve node path: " + path);
    return {{"node_path", node->value("path", "")}, {"groups", node->value("groups", json::array())}};
}

json send_group_set(const std::string &path, const std::vector<std::string> &groups) {
    proto::NodeGroupsSetRequest req;
    req.path = path;
    req.groups = groups;
    return call<proto::method::nodeGroupsSet>(req);
}

void print_groups(const json &result) { print_object(result, fields_joined(result, {"node_path", "groups"})); }

std::regex make_regex(const std::string &pattern, bool insensitive) {
    try {
        return std::regex(pattern, insensitive ? std::regex::ECMAScript | std::regex::icase : std::regex::ECMAScript);
    } catch (const std::regex_error &e) {
        throw XoError("invalid regular expression '" + pattern + "': " + e.what(), exit_code::Usage);
    }
}

std::string lower(std::string s) {
    for (auto &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool blank(const std::optional<std::string> &s) {
    return !s || s->find_first_not_of(" \t\r\n") == std::string::npos;
}

// ---------------------------------------------------------------------------
// Verb groups

void add_find(CLI::App *node) {
    struct Args {
        std::optional<std::string> name, iname, regex, regexi, type, group;
        int offset = 0;
        std::optional<int> limit;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = node->add_subcommand("find", "Find nodes in the active scene.");
    cmd->add_option("--name", a->name, "Substring match on node name.");
    cmd->add_option("--iname", a->iname, "Case-insensitive substring match on node name.");
    cmd->add_option("--regex", a->regex, "Regex match on node name.");
    cmd->add_option("--regexi", a->regexi, "Case-insensitive regex match on node name.");
    cmd->add_option("--type", a->type, "Exact Godot class name.");
    cmd->add_option("--group", a->group, "Group name the node must belong to.");
    cmd->add_option("--offset", a->offset, "Number of results to skip.");
    cmd->add_option("--limit", a->limit, "Maximum number of results to return.");
    cmd->callback([a] {
        if (a->offset < 0)
            throw XoError("--offset must be 0 or greater", exit_code::Usage);
        if (a->limit && *a->limit < 0)
            throw XoError("--limit must be 0 or greater", exit_code::Usage);
        std::optional<std::regex> re, rei;
        if (a->regex && !a->regex->empty())
            re = make_regex(*a->regex, false);
        if (a->regexi && !a->regexi->empty())
            rei = make_regex(*a->regexi, true);

        const json tree = fetch_full_scene_tree();
        json rows = json::array();
        flatten(tree.value("root_node", json(nullptr)), rows);
        json out = json::array();
        int skipped = 0;
        for (const auto &n : rows) {
            const std::string name = n.value("name", "");
            if (a->name && name.find(*a->name) == std::string::npos)
                continue;
            if (a->iname && lower(name).find(lower(*a->iname)) == std::string::npos)
                continue;
            if (re && !std::regex_search(name, *re))
                continue;
            if (rei && !std::regex_search(name, *rei))
                continue;
            if (a->type && n.value("type", "") != *a->type)
                continue;
            if (a->group) {
                const json groups = n.value("groups", json::array());
                if (std::find(groups.begin(), groups.end(), json(*a->group)) == groups.end())
                    continue;
            }
            if (skipped < a->offset) {
                ++skipped;
                continue;
            }
            if (a->limit && static_cast<int>(out.size()) >= *a->limit)
                break;
            out.push_back(n);
        }
        print_nodes(out);
    });
}

void add_children(CLI::App *node) {
    struct Args {
        std::string path;
        bool recurse = false;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = node->add_subcommand("children", "List children of a node.");
    cmd->add_option("path", a->path, "Absolute node path in the active scene, such as /Main/Camera3D.")->required();
    cmd->add_flag("--recurse", a->recurse, "Recurse through all descendants.");
    cmd->callback([a] {
        const json tree = fetch_full_scene_tree();
        const json root = tree.value("root_node", json(nullptr));
        const json *found = find_node(a->path, root);
        if (found == nullptr)
            throw XoError("Could not resolve node path: " + a->path);
        json rows = json::array();
        for (const auto &child : found->value("children", json::array())) {
            if (a->recurse)
                flatten(child, rows);
            else
                rows.push_back(flat(child));
        }
        print_nodes(rows);
    });
}

void add_property(CLI::App *node) {
    auto *property = node->add_subcommand("property", "Node property metadata.");
    property->require_subcommand(1);

    auto list_path = std::make_shared<std::optional<std::string>>();
    property->add_subcommand("list", "List available properties for a node.")
        ->callback([list_path] {
            proto::NodePropertyListRequest req;
            req.path = *list_path;
            print_properties(call<proto::method::nodePropertyList>(req),
                             {"name", "type", "class_name", "hint", "hint_string", "usage"});
        })
        ->add_option("node_path", *list_path, "Optional absolute node path. Defaults to / for the edited scene root.");

    struct GetArgs {
        std::string path;
        std::optional<std::string> names;
    };
    auto g = std::make_shared<GetArgs>();
    auto *get = property->add_subcommand("get", "Get properties from a node in the active scene.");
    get->add_option("node_path", g->path, "Absolute node path in the active scene, such as /Main/Camera3D.")->required();
    get->add_option("property_names", g->names, "Optional comma-separated property list.");
    get->callback([g] {
        proto::NodeGetPropertiesRequest req;
        req.path = g->path;
        const auto names = parse_csv(g->names);
        if (!names.empty())
            req.properties = names;
        print_properties(call<proto::method::nodeGetProperties>(req), {"name", "value"});
    });

    struct SetArgs {
        std::string path;
        std::string property;
        std::optional<std::string> value;
        bool nil = false;
    };
    auto s = std::make_shared<SetArgs>();
    auto *set = property->add_subcommand("set", "Set a property on a node in the active scene.");
    set->add_option("node_path", s->path, "Absolute node path in the active scene, such as /Main/Camera3D.")->required();
    set->add_option("property_name", s->property, "Property name to update.")->required();
    set->add_option("value", s->value, "Value string to pass through str_to_var on the editor side.");
    set->add_flag("--nil", s->nil, "Set the property to nil.");
    set->callback([s] {
        if (s->nil == s->value.has_value())
            throw XoError("Provide either a VALUE or --nil", exit_code::Usage);
        proto::NodeSetPropertyRequest req;
        req.path = s->path;
        req.property_name = s->property;
        req.value = s->value;
        req.is_nil = s->nil;
        json result = call<proto::method::nodeSetProperty>(req);
        print_object(result, fields_of(result, kPropertySetFields));
    });
}

void add_array(CLI::App *node) {
    auto *array = node->add_subcommand("array", "Mutate array properties on nodes.");
    array->require_subcommand(1);

    auto ap = std::make_shared<proto::NodeArrayAppendRequest>();
    auto *append = array->add_subcommand("append", "Append a value to an array property.");
    append->add_option("path", ap->path, "Absolute node path in the active scene.")->required();
    append->add_option("property_name", ap->property_name, "Array property name.")->required();
    append->add_option("value", ap->value, "Value string to pass through str_to_var on the editor side.")->required();
    append->callback([ap] {
        json result = call<proto::method::nodeArrayAppend>(*ap);
        print_object(result, fields_of(result, kPropertySetFields));
    });

    auto rm = std::make_shared<proto::NodeArrayRemoveRequest>();
    auto *remove = array->add_subcommand("remove", "Remove a value or index from an array property.");
    remove->add_option("path", rm->path, "Absolute node path in the active scene.")->required();
    remove->add_option("property_name", rm->property_name, "Array property name.")->required();
    remove->add_option("--index", rm->index, "Zero-based index to remove.");
    remove->add_option("--value", rm->value, "Value string to pass through str_to_var and remove by equality.");
    remove->callback([rm] {
        if (rm->index.has_value() == rm->value.has_value())
            throw XoError("Provide exactly one of --index or --value", exit_code::Usage);
        json result = call<proto::method::nodeArrayRemove>(*rm);
        print_object(result, fields_of(result, kPropertySetFields));
    });
}

void add_group(CLI::App *node) {
    auto *group = node->add_subcommand("group", "Manage node groups.");
    group->require_subcommand(1);

    auto get_path = std::make_shared<std::string>();
    auto *get = group->add_subcommand("get", "Get groups for a node.");
    get->add_option("path", *get_path, "Absolute node path in the active scene.")->required();
    get->callback([get_path] { print_groups(current_groups(*get_path)); });

    struct SetArgs {
        std::string path;
        std::optional<std::string> groups;
    };
    auto s = std::make_shared<SetArgs>();
    auto *set = group->add_subcommand("set", "Set the groups for a node.");
    set->add_option("path", s->path, "Absolute node path in the active scene.")->required();
    set->add_option("groups", s->groups, "Optional comma-separated list of groups. Omit to clear all groups.");
    set->callback([s] { print_groups(send_group_set(s->path, parse_csv(s->groups))); });

    struct OneArgs {
        std::string path;
        std::string group;
    };
    auto ad = std::make_shared<OneArgs>();
    auto *add = group->add_subcommand("add", "Add a group to a node.");
    add->add_option("path", ad->path, "Absolute node path in the active scene.")->required();
    add->add_option("group", ad->group, "Group name to add.")->required();
    add->callback([ad] {
        auto groups = current_groups(ad->path)["groups"].get<std::vector<std::string>>();
        if (std::find(groups.begin(), groups.end(), ad->group) == groups.end())
            groups.push_back(ad->group);
        print_groups(send_group_set(ad->path, groups));
    });

    auto rm = std::make_shared<OneArgs>();
    auto *remove = group->add_subcommand("remove", "Remove a group from a node.");
    remove->add_option("path", rm->path, "Absolute node path in the active scene.")->required();
    remove->add_option("group", rm->group, "Group name to remove.")->required();
    remove->callback([rm] {
        std::vector<std::string> groups;
        const json current = current_groups(rm->path);
        for (const auto &g : current["groups"])
            if (g.get<std::string>() != rm->group)
                groups.push_back(g.get<std::string>());
        print_groups(send_group_set(rm->path, groups));
    });
}

void add_structure_verbs(CLI::App *node) {
    auto del = std::make_shared<proto::NodeDeleteRequest>();
    auto *remove = node->add_subcommand("delete", "Delete a node from the active scene.");
    remove->add_option("path", del->path, "Absolute node path in the active scene.")->required();
    remove->callback([del] {
        json result = call<proto::method::nodeDelete>(*del);
        print_object(result, fields_of(result, {"path"}));
    });

    auto dup = std::make_shared<proto::NodeDuplicateRequest>();
    auto *duplicate = node->add_subcommand("duplicate", "Duplicate a node subtree into a target path.");
    duplicate->add_option("source_path", dup->source_path, "Absolute source node path in the active scene.")->required();
    duplicate->add_option("target_path", dup->target_path, "Absolute target path including the duplicated node name.")
        ->required();
    duplicate->callback([dup] {
        json result = call<proto::method::nodeDuplicate>(*dup);
        print_object(result, fields_of(result, kNodeResultFields));
    });

    auto ren = std::make_shared<proto::NodeRenameRequest>();
    auto *rename = node->add_subcommand("rename", "Rename a node without moving it.");
    rename->add_option("path", ren->path, "Absolute node path in the active scene.")->required();
    rename->add_option("new_name", ren->new_name, "New node name.")->required();
    rename->callback([ren] {
        json result = call<proto::method::nodeRename>(*ren);
        print_object(result, fields_of(result, kNodeResultFields));
    });

    auto mv = std::make_shared<proto::NodeMoveRequest>();
    auto *move = node->add_subcommand("move", "Move or reparent a node in the active scene.");
    move->add_option("node_path", mv->path, "Absolute node path in the active scene.")->required();
    move->add_option("new_path", mv->new_path, "Optional new parent path.");
    move->add_option("--index", mv->index, "Sibling index for the move.");
    move->callback([mv] {
        if (!mv->new_path && !mv->index)
            throw XoError("Provide NEW_PATH or --index", exit_code::Usage);
        json result = call<proto::method::nodeMove>(*mv);
        print_object(result, fields_of(result, kNodeResultFields));
    });

    auto cr = std::make_shared<proto::NodeCreateRequest>();
    auto *create = node->add_subcommand("create", "Create a node in the active scene.");
    create->add_option("path", cr->path, "Absolute node path including the new node name, such as /Main/Camera3D.")
        ->required();
    create->add_option("--type", cr->type, "Built-in Godot node class to instantiate.");
    create->add_option("--scene-type", cr->scene_type, "Scene path to instantiate, such as res://actors/enemy.tscn.");
    create->callback([cr] {
        if (blank(cr->type) == blank(cr->scene_type))
            throw XoError("Provide exactly one of --type or --scene-type", exit_code::Usage);
        json result = call<proto::method::nodeCreate>(*cr);
        print_object(result, fields_of(result, kNodeResultFields));
    });
}

void add_transform_verbs(CLI::App *node) {
    auto t2 = std::make_shared<proto::NodeTransform2DRequest>();
    auto *transform2d = node->add_subcommand("transform2d", "Convenience API to set the transform for a node.");
    transform2d->add_option("path", t2->path, "Absolute node path in the active scene.")->required();
    transform2d->add_option("--position", t2->position,
                            "Node2D position. Accepts a Variant string or a convenience x,y form.");
    transform2d->add_option("--rotation", t2->rotation, "Node2D rotation in degrees.");
    transform2d->add_option("--rotation-radians", t2->rotation_radians, "Node2D rotation in radians.");
    transform2d->add_option("--scale", t2->scale, "Node2D scale. Accepts a Variant string or a convenience x,y form.");
    transform2d->add_option("--skew", t2->skew, "Node2D skew in radians.");
    transform2d->callback([t2] {
        if (t2->rotation && t2->rotation_radians)
            throw XoError("Provide only one of --rotation or --rotation-radians", exit_code::Usage);
        if (!t2->position && !t2->rotation && !t2->rotation_radians && !t2->scale && !t2->skew)
            throw XoError("Provide at least one transform value", exit_code::Usage);
        json result = call<proto::method::nodeTransform2D>(*t2);
        print_object(result, fields_of(result, kTransformFields));
    });

    auto t3 = std::make_shared<proto::NodeTransform3DRequest>();
    auto *transform3d = node->add_subcommand("transform3d", "Convenience API to set the transform for a node.");
    transform3d->add_option("path", t3->path, "Absolute node path in the active scene.")->required();
    transform3d->add_option("--position", t3->position,
                            "Node3D position. Accepts a Variant string or a convenience x,y,z form.");
    transform3d->add_option("--rotation", t3->rotation, "Node3D rotation in degrees.");
    transform3d->add_option("--rotation-radians", t3->rotation_radians, "Node3D rotation in radians.");
    transform3d->add_option("--rotation-quaternion", t3->rotation_quaternion,
                            "Node3D rotation quaternion. Accepts a Variant string or a convenience x,y,z,w form.");
    transform3d->add_option(
        "--rotation-basis", t3->rotation_basis,
        "Node3D rotation basis. Accepts a Variant string or a convenience 9-number comma-separated form.");
    transform3d->add_option("--scale", t3->scale, "Node3D scale. Accepts a Variant string or a convenience x,y,z form.");
    transform3d->add_option("--rotation-order", t3->rotation_order,
                            "Euler rotation order. Defaults to yxz when an Euler rotation is provided.");
    transform3d->add_flag("--top-level", t3->top_level, "Set the top_level property. Defaults to false when omitted.");
    transform3d->callback([t3] {
        const int rotations = int(bool(t3->rotation)) + int(bool(t3->rotation_radians)) +
                              int(bool(t3->rotation_quaternion)) + int(bool(t3->rotation_basis));
        if (rotations > 1)
            throw XoError(
                "Provide only one of --rotation, --rotation-radians, --rotation-quaternion, or --rotation-basis",
                exit_code::Usage);
        if (!t3->position && rotations == 0 && !t3->scale && !t3->rotation_order && !t3->top_level)
            throw XoError("Provide at least one transform value", exit_code::Usage);
        json result = call<proto::method::nodeTransform3D>(*t3);
        print_object(result, fields_of(result, kTransformFields));
    });
}

void add_fit_shape(CLI::App *node) {
    auto fs = std::make_shared<proto::NodeFitShapeRequest>();
    auto *cmd = node->add_subcommand(
        "fit-shape", "Size a CollisionShape2D/3D to the visual bounds of its siblings (or one source node).");
    cmd->footer("2D uses Sprite2D and Control rects and creates a RectangleShape2D. 3D recursively scans Node3D "
                "sources, including instanced model descendants, and merges visual AABBs into a BoxShape3D. The "
                "shape node is moved to the bounds' center. Sources without readable visual bounds produce "
                "warnings; an instanced model can require Editable Children or an explicit --source.");
    cmd->add_option("node", fs->node_path, "Absolute CollisionShape2D or CollisionShape3D path.")->required();
    cmd->add_option("--source", fs->source_path, "Node whose visuals to fit; defaults to the shape's siblings.");
    cmd->add_option("--padding", fs->padding, "Extra padding around the bounds.")->capture_default_str();
    cmd->add_option("--shape", fs->shape_type,
                    "Shape kind: box, sphere, capsule, cylinder (3D) or rectangle, circle, capsule (2D).");
    cmd->callback([fs] {
        json result = call<proto::method::nodeFitShape>(*fs);
        Fields fields = fields_joined(result, {"node_path", "shape_type"});
        for (const auto &f : fields_joined(result, {"size", "position", "sources"}, ", "))
            fields.push_back(f);
        fields.push_back(fields_joined(result, {"warnings"}, " | ")[0]);
        print_object(result, fields);
    });

    auto gc = std::make_shared<proto::NodeGenerateCollisionRequest>();
    auto *gcmd = node->add_subcommand(
        "generate-collision", "Create or refresh a physics body + CollisionShape3D under MeshInstance3D node(s).");
    gcmd->add_option("node", gc->node_path, "Absolute MeshInstance3D path (or subtree root with --recursive).")
        ->required();
    gcmd->add_option("--body", gc->body, "Body kind: static (default), rigid, area, character, animatable.");
    gcmd->add_option("--shape", gc->shape,
                     "Shape kind: trimesh, convex, box, sphere, capsule, cylinder (defaults: trimesh/convex).");
    gcmd->add_flag("--recursive", gc->recursive, "Process all MeshInstance3D descendants under NODE.");
    gcmd->add_flag("--refresh", gc->refresh, "Rebuild only previously generated colliders from their current meshes.");
    gcmd->callback([gc] {
        if (gc->refresh && (gc->body || gc->shape))
            throw XoError("--refresh keeps stored body and shape; do not pass --body or --shape", exit_code::Usage);
        json result = call<proto::method::nodeGenerateCollision>(*gc);
        std::vector<Fields> rows;
        for (const auto &c : result.value("colliders", json::array()))
            rows.push_back(fields_of(c, {"mesh_path", "body_path", "body_type", "shape", "shape_type", "status"}));
        if (options().format() == OutputFormat::Json)
            print_json(result);
        else
            print_list(result.value("colliders", json::array()), rows);
    });
}

} // namespace

void add_node_commands(CLI::App &app) {
    auto *node = app.add_subcommand("node", "Node-related commands.");
    node->require_subcommand(1);
    add_property(node);
    add_array(node);
    add_find(node);
    add_children(node);
    add_group(node);
    add_structure_verbs(node);
    add_transform_verbs(node);
    add_fit_shape(node);
}

} // namespace xo::cli
