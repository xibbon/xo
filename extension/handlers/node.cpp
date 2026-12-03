// node requests (port of the node* cases in Xogot/Mac/XogotRemoteControl.swift
// and nodeFitShape in XogotRemoteControl+Workflows.swift).
//
// Each change to the scene is one undoable editor action. The Xogot fork has
// helpers for delete, rename, reparent and attach (EditorXogot.std*); here
// the same undo steps are made with EditorUndoRedoManager.
#include <algorithm>
#include <functional>
#include <limits>
#include <set>

#include <godot_cpp/classes/animatable_body3d.hpp>
#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/capsule_shape2d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/character_body3d.hpp>
#include <godot_cpp/classes/circle_shape2d.hpp>
#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/collision_object3d.hpp>
#include <godot_cpp/classes/collision_shape2d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/convex_polygon_shape3d.hpp>
#include <godot_cpp/classes/cylinder_shape3d.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node2d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/rectangle_shape2d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/rigid_body3d.hpp>
#include <godot_cpp/classes/shape2d.hpp>
#include <godot_cpp/classes/shape3d.hpp>
#include <godot_cpp/classes/sphere_shape3d.hpp>
#include <godot_cpp/classes/sprite2d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/visual_instance3d.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

// ---------------------------------------------------------------------------
// Nodes

/// normalizedNodePath: the trimmed path, or the default when it is empty.
std::string normalized_path(const std::optional<std::string> &path, const std::string &fallback) {
    const std::string t = trim(path.value_or(""));
    return t.empty() ? fallback : t;
}

/// Finds a node, or fails with the Swift message "Could not resolve <what>: <path>".
Node *node_at(const std::string &path, Node *root, const char *what = "node path") {
    Node *node = resolve_node(path, root);
    if (node == nullptr)
        fail(std::string("Could not resolve ") + what + ": " + path);
    return node;
}

void mark_unsaved() { EditorInterface::get_singleton()->mark_scene_as_unsaved(); }

proto::NodeCreateResult node_result(Node *node, Node *root) {
    proto::NodeCreateResult r;
    r.path = editor_path(root, node);
    r.name = to_std(String(node->get_name()));
    r.type = to_std(node->get_class());
    const String scene = node->get_scene_file_path();
    if (!scene.is_empty())
        r.scene_file_path = to_std(scene);
    return r;
}

proto::NodeTransformResult transform_result(Node *node, Node *root) {
    proto::NodeTransformResult r;
    r.path = editor_path(root, node);
    r.name = to_std(String(node->get_name()));
    r.type = to_std(node->get_class());
    return r;
}

/// The value text that the Swift server returns (Variant.description). A nil
/// value or a null object gives an empty string.
std::string value_text(const Variant &v) {
    if (v.get_type() == Variant::NIL || (v.get_type() == Variant::OBJECT && Object::cast_to<Object>(v) == nullptr))
        return "";
    return to_std(String(v));
}

/// The groups that are saved with the scene. Godot has no public
/// get_persistent_groups, so internal groups (they start with "_") are left out.
std::vector<std::string> persistent_groups(Node *node) {
    std::vector<std::string> out;
    const TypedArray<StringName> groups = node->get_groups();
    for (int64_t i = 0; i < groups.size(); ++i) {
        const std::string g = to_std(String(StringName(groups[i])));
        if (!g.empty() && g[0] != '_')
            out.push_back(g);
    }
    std::sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) {
        return to_godot(a).nocasecmp_to(to_godot(b)) < 0;
    });
    return out;
}

/// The nodes in the subtree of `node` (the node included) that `owner` owns.
void owned_nodes(Node *node, Node *owner, std::vector<Node *> &out) {
    if (node->get_owner() == owner)
        out.push_back(node);
    for (int64_t i = 0; i < node->get_child_count(); ++i)
        owned_nodes(node->get_child(i), owner, out);
}

/// normalizedChildInsertIndex in the Swift server.
int32_t child_insert_index(const std::optional<std::int64_t> &requested, Node *parent, bool for_reparent) {
    // move_child and reparent positions do not count internal children.
    const int64_t count = std::max<int64_t>(parent->get_child_count(false), 0);
    const int64_t last = for_reparent ? count : std::max<int64_t>(count - 1, 0);
    if (!requested || *requested < 0)
        return static_cast<int32_t>(last);
    return static_cast<int32_t>(std::min<int64_t>(*requested, last));
}

// ---------------------------------------------------------------------------
// Properties

bool has_property(Object *object, const std::string &name) {
    const TypedArray<Dictionary> list = object->get_property_list();
    const String n = to_godot(name);
    for (int64_t i = 0; i < list.size(); ++i) {
        if (String(Dictionary(list[i])["name"]) == n)
            return true;
    }
    return false;
}

void ensure_node_has_property(Node *node, const std::string &name) {
    if (!has_property(node, name))
        fail("Property '" + name + "' is not available on node type '" + to_std(node->get_class()) + "'");
}

/// XPropInfo.getUserVisibleName: the type name to show for a property.
std::string user_visible_type(const Dictionary &info) {
    const auto type = static_cast<Variant::Type>(int64_t(info["type"]));
    const String class_name = info["class_name"];
    const int64_t usage = info["usage"];
    const int64_t hint = info["hint"];
    const String hint_string = info["hint_string"];
    switch (type) {
    case Variant::NIL:
        return "Variant";
    case Variant::INT:
        if ((usage & PROPERTY_USAGE_CLASS_IS_ENUM) && !class_name.is_empty() && !class_name.begins_with("res://"))
            return to_std(class_name);
        return "int";
    case Variant::ARRAY:
        if (hint == PROPERTY_HINT_ARRAY_TYPE && !hint_string.is_empty() && !hint_string.begins_with("res://"))
            return "[" + to_std(hint_string) + "]";
        return "Array";
    case Variant::OBJECT:
        return class_name.is_empty() ? "Object" : to_std(class_name);
    default:
        return to_std(Variant::get_type_name(type));
    }
}

/// The property list without names that start with "_", without duplicates,
/// sorted by name (publicPropertyInfos in the Swift server).
std::vector<Dictionary> public_properties(Object *object) {
    const TypedArray<Dictionary> list = object->get_property_list();
    std::vector<Dictionary> out;
    std::set<std::string> seen;
    for (int64_t i = 0; i < list.size(); ++i) {
        Dictionary info = list[i];
        const std::string name = to_std(String(info["name"]));
        if (name.empty() || name[0] == '_' || !seen.insert(name).second)
            continue;
        out.push_back(info);
    }
    std::stable_sort(out.begin(), out.end(), [](const Dictionary &a, const Dictionary &b) {
        return String(a["name"]).nocasecmp_to(String(b["name"])) < 0;
    });
    return out;
}

/// Godot writes a zero value when a property gets an unrelated type. Allow
/// the conversions that Godot does, and refuse the others (checkAssignable).
void check_assignable(const Variant &new_value, const Variant &old_value, const std::string &property, Node *node) {
    const Variant::Type from = new_value.get_type();
    const Variant::Type to = old_value.get_type();
    if (from == to)
        return;
    auto in = [](Variant::Type t, std::initializer_list<Variant::Type> set) {
        return std::find(set.begin(), set.end(), t) != set.end();
    };
    auto packed_or_array = [&](Variant::Type t) {
        return in(t, {Variant::ARRAY, Variant::PACKED_BYTE_ARRAY, Variant::PACKED_INT32_ARRAY,
                      Variant::PACKED_INT64_ARRAY, Variant::PACKED_FLOAT32_ARRAY, Variant::PACKED_FLOAT64_ARRAY,
                      Variant::PACKED_STRING_ARRAY, Variant::PACKED_VECTOR2_ARRAY, Variant::PACKED_VECTOR3_ARRAY,
                      Variant::PACKED_COLOR_ARRAY});
    };
    const auto numeric = {Variant::BOOL, Variant::INT, Variant::FLOAT};
    const auto textual = {Variant::STRING, Variant::STRING_NAME, Variant::NODE_PATH};
    if (in(from, numeric) && in(to, numeric))
        return;
    if (in(from, textual) && in(to, textual))
        return;
    if (packed_or_array(from) && packed_or_array(to))
        return;
    if (from == Variant::NIL || to == Variant::NIL || from == Variant::OBJECT || to == Variant::OBJECT)
        return;
    const std::pair<Variant::Type, Variant::Type> int_vectors[] = {{Variant::VECTOR2, Variant::VECTOR2I},
                                                                   {Variant::VECTOR3, Variant::VECTOR3I},
                                                                   {Variant::VECTOR4, Variant::VECTOR4I},
                                                                   {Variant::RECT2, Variant::RECT2I}};
    for (const auto &pair : int_vectors) {
        if ((from == pair.first && to == pair.second) || (from == pair.second && to == pair.first))
            return;
    }
    fail("'" + property + "' on " + to_std(node->get_class()) + " is " + to_std(Variant::get_type_name(to)) +
         ", but the value parsed as " + to_std(Variant::get_type_name(from)) +
         " (Godot would store a zeroed value rather than fail). Check the quoting: strings need "
         "'\"text\"', structured values must be unquoted like 'Vector2(50, 60)'.");
}

/// Sets several properties of a node in one undoable action (applyNodePropertyChanges).
void apply_property_changes(Node *node, Node *root, const std::vector<std::pair<std::string, Variant>> &changes,
                            const std::string &action_name) {
    if (changes.empty())
        return;
    ensure_instance_edit_will_save(node, root);
    std::vector<Variant> old_values;
    for (const auto &change : changes) {
        ensure_node_has_property(node, change.first);
        old_values.push_back(node->get(to_godot(change.first)));
    }
    UndoAction action(action_name, root);
    for (const auto &change : changes)
        action->add_do_property(node, to_godot(change.first), change.second);
    for (std::size_t i = 0; i < changes.size(); ++i)
        action->add_undo_property(node, to_godot(changes[i].first), old_values[i]);
    action.commit();
    mark_unsaved();
}

// ---------------------------------------------------------------------------
// Value parsers for the transform requests

/// "1, 2, 3" with exactly `count` numbers. Returns false for any other text.
bool comma_doubles(const std::string &raw, std::size_t count, std::vector<double> &out) {
    out.clear();
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = raw.find(',', start);
        const std::string part = trim(raw.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (part.empty())
            return false;
        char *end = nullptr;
        const double v = std::strtod(part.c_str(), &end);
        if (end != part.c_str() + part.size())
            return false;
        out.push_back(v);
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return out.size() == count;
}

double parse_double(const std::string &raw, const std::string &field) {
    const std::string t = trim(raw);
    if (t.empty())
        fail(field + " may not be empty");
    char *end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (end == t.c_str() + t.size())
        return v;
    const Variant parsed = parse_variant(t, field);
    if (parsed.get_type() == Variant::FLOAT || parsed.get_type() == Variant::INT)
        return double(parsed);
    fail("Could not parse " + field + " as a number");
}

Vector2 parse_vector2(const std::string &raw, const std::string &field) {
    std::vector<double> v;
    if (comma_doubles(raw, 2, v))
        return Vector2(v[0], v[1]);
    const Variant parsed = parse_variant(raw, field);
    if (parsed.get_type() == Variant::VECTOR2)
        return parsed;
    if (parsed.get_type() == Variant::VECTOR2I)
        return Vector2(Vector2i(parsed));
    fail("Could not parse " + field + " as a Vector2");
}

Vector3 parse_vector3(const std::string &raw, const std::string &field) {
    std::vector<double> v;
    if (comma_doubles(raw, 3, v))
        return Vector3(v[0], v[1], v[2]);
    const Variant parsed = parse_variant(raw, field);
    if (parsed.get_type() == Variant::VECTOR3)
        return parsed;
    if (parsed.get_type() == Variant::VECTOR3I)
        return Vector3(Vector3i(parsed));
    fail("Could not parse " + field + " as a Vector3");
}

Quaternion parse_quaternion(const std::string &raw, const std::string &field) {
    std::vector<double> v;
    if (comma_doubles(raw, 4, v))
        return Quaternion(v[0], v[1], v[2], v[3]);
    const Variant parsed = parse_variant(raw, field);
    if (parsed.get_type() == Variant::QUATERNION)
        return parsed;
    fail("Could not parse " + field + " as a Quaternion");
}

Basis parse_basis(const std::string &raw, const std::string &field) {
    std::vector<double> v;
    if (comma_doubles(raw, 9, v))
        return Basis(Vector3(v[0], v[1], v[2]), Vector3(v[3], v[4], v[5]), Vector3(v[6], v[7], v[8]));
    const Variant parsed = parse_variant(raw, field);
    if (parsed.get_type() == Variant::BASIS)
        return parsed;
    fail("Could not parse " + field + " as a Basis");
}

int64_t parse_euler_order(const std::optional<std::string> &raw) {
    std::string n = trim(raw.value_or("yxz"));
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (n == "xyz")
        return EULER_ORDER_XYZ;
    if (n == "xzy")
        return EULER_ORDER_XZY;
    if (n == "yzx")
        return EULER_ORDER_YZX;
    if (n == "yxz")
        return EULER_ORDER_YXZ;
    if (n == "zxy")
        return EULER_ORDER_ZXY;
    if (n == "zyx")
        return EULER_ORDER_ZYX;
    fail("Unsupported rotation order '" + raw.value_or("") + "'");
}

// ---------------------------------------------------------------------------
// Handlers

proto::NodePropertyListResult list_properties(const proto::NodePropertyListRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "/");
    Node *node = node_at(path, root);
    proto::NodePropertyListResult r;
    r.node_path = path;
    for (const Dictionary &info : public_properties(node)) {
        proto::NodePropertyInfo p;
        p.name = to_std(String(info["name"]));
        p.type = user_visible_type(info);
        p.class_name = to_std(String(info["class_name"]));
        p.hint = std::to_string(int64_t(info["hint"]));
        p.hint_string = to_std(String(info["hint_string"]));
        p.usage = int64_t(info["usage"]);
        r.properties.push_back(std::move(p));
    }
    return r;
}

proto::NodeGetPropertiesResult get_properties(const proto::NodeGetPropertiesRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    Node *node = node_at(path, root);
    const std::vector<Dictionary> available = public_properties(node);
    std::vector<std::string> names;
    if (req.properties && !req.properties->empty()) {
        std::set<std::string> known;
        for (const Dictionary &info : available)
            known.insert(to_std(String(info["name"])));
        std::string missing;
        for (const auto &name : *req.properties) {
            if (!known.count(name))
                missing += (missing.empty() ? "" : ", ") + name;
        }
        if (!missing.empty())
            fail("Unknown property name(s): " + missing);
        names = *req.properties;
    } else {
        for (const Dictionary &info : available)
            names.push_back(to_std(String(info["name"])));
    }
    proto::NodeGetPropertiesResult r;
    r.node_path = path;
    for (const auto &name : names)
        r.properties.push_back({name, value_text(node->get(to_godot(name)))});
    return r;
}

proto::NodeSetPropertyResult set_property(const proto::NodeSetPropertyRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    const std::string property = trim(req.property_name);
    if (property.empty())
        fail("Property name may not be empty");
    if (req.is_nil == req.value.has_value())
        fail("Provide either a value or nil");
    Node *node = node_at(path, root);
    ensure_instance_edit_will_save(node, root);
    if (!has_property(node, property))
        fail("Unknown property name '" + property + "'");

    Variant new_value;
    if (!req.is_nil) {
        try {
            new_value = parse_variant(*req.value, "property");
        } catch (const RpcError &) {
            fail("Could not parse property value '" + *req.value + "'");
        }
    }
    const StringName name = to_godot(property);
    const Variant old_value = node->get(name);
    if (!req.is_nil && old_value.get_type() != Variant::NIL)
        check_assignable(new_value, old_value, property, node);

    UndoAction action("Update property " + property, root);
    action->add_do_property(node, name, new_value);
    action->add_undo_property(node, name, old_value);
    action.commit();
    mark_unsaved();
    return {path, property, value_text(node->get(name))};
}

/// Changes a copy of an Array property, then sets it in one undoable action.
template <class F>
proto::NodeSetPropertyResult mutate_array(const std::string &raw_path, const std::string &raw_property,
                                          const std::string &action_name, F mutation) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(raw_path, "");
    const std::string property = trim(raw_property);
    if (property.empty())
        fail("Property name may not be empty");
    Node *node = node_at(path, root);
    ensure_instance_edit_will_save(node, root);
    ensure_node_has_property(node, property);
    const StringName name = to_godot(property);
    const Variant old_value = node->get(name);
    if (old_value.get_type() != Variant::ARRAY)
        fail("Property '" + property + "' is not an Array");
    Array array = Array(old_value).duplicate();
    mutation(array);

    UndoAction action(action_name, root);
    action->add_do_property(node, name, array);
    action->add_undo_property(node, name, old_value);
    action.commit();
    mark_unsaved();
    return {path, property, value_text(node->get(name))};
}

proto::NodeGroupsResult set_groups(const proto::NodeGroupsSetRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    Node *node = node_at(path, root);
    ensure_instance_edit_will_save(node, root);

    std::set<std::string> unique;
    for (const auto &g : req.groups) {
        const std::string t = trim(g);
        if (!t.empty())
            unique.insert(t);
    }
    const std::vector<std::string> existing = persistent_groups(node);
    std::vector<std::string> removed, added;
    for (const auto &g : existing) {
        if (!unique.count(g))
            removed.push_back(g);
    }
    for (const auto &g : unique) {
        if (std::find(existing.begin(), existing.end(), g) == existing.end())
            added.push_back(g);
    }
    if (!removed.empty() || !added.empty()) {
        UndoAction action("Set Node Groups", root);
        for (const auto &g : removed) {
            action->add_do_method(node, "remove_from_group", StringName(to_godot(g)));
            action->add_undo_method(node, "add_to_group", StringName(to_godot(g)), true);
        }
        for (const auto &g : added) {
            action->add_do_method(node, "add_to_group", StringName(to_godot(g)), true);
            action->add_undo_method(node, "remove_from_group", StringName(to_godot(g)));
        }
        action.commit();
    }
    mark_unsaved();
    return {path, persistent_groups(node)};
}

proto::NodeDeleteResult delete_node(const proto::NodeDeleteRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    Node *node = node_at(path, root);
    ensure_instance_edit_will_save(node, root);
    if (node == root)
        fail("Cannot delete the scene root node");
    Node *parent = node->get_parent();
    if (parent == nullptr)
        fail("Node has no parent: " + path);

    // remove_child clears the owners in the subtree, so undo sets them again.
    std::vector<Node *> owned;
    owned_nodes(node, root, owned);
    const int32_t index = node->get_index(false);
    UndoAction action("Remove Node", root);
    action->add_do_method(parent, "remove_child", node);
    action->add_undo_method(parent, "add_child", node, true);
    action->add_undo_method(parent, "move_child", node, index);
    for (Node *n : owned)
        action->add_undo_method(n, "set_owner", root);
    action->add_undo_reference(node);
    action.commit();
    mark_unsaved();
    return {path};
}

/// Adds a new node (and its subtree) under `parent` in one undoable action.
/// `owned` lists the nodes that get the scene root as owner.
void attach_node(Node *parent, Node *node, const std::vector<Node *> &owned, Node *root, const std::string &name) {
    UndoAction action(name, root);
    action->add_do_method(parent, "add_child", node, true);
    for (Node *n : owned)
        action->add_do_method(n, "set_owner", root);
    action->add_do_reference(node);
    action->add_undo_method(parent, "remove_child", node);
    action.commit();
    mark_unsaved();
}

proto::NodeCreateResult duplicate_node(const proto::NodeDuplicateRequest &req) {
    Node *root = edited_scene_root();
    const std::string source_path = normalized_path(req.source_path, "");
    Node *source = node_at(source_path, root, "source node path");
    const auto [parent_path, target_name] = split_creation_path(req.target_path);
    Node *parent = node_at(parent_path, root, "target parent node path");
    ensure_instance_edit_will_save(parent, root);

    Node *duplicated = source->duplicate(Node::DUPLICATE_SIGNALS | Node::DUPLICATE_GROUPS | Node::DUPLICATE_SCRIPTS |
                                         Node::DUPLICATE_USE_INSTANTIATION);
    if (duplicated == nullptr)
        fail("Could not duplicate node at " + source_path);
    duplicated->set_name(to_godot(target_name));

    // The copies of the nodes that the source scene owns get the new owner.
    // Nodes inside instanced scenes keep their instance owner.
    Node *source_owner = source->get_owner() != nullptr ? source->get_owner() : source;
    std::vector<Node *> subtree;
    std::function<void(Node *)> collect = [&](Node *n) {
        if (n == duplicated) {
            subtree.push_back(n);
        } else {
            Node *original = source->get_node_or_null(duplicated->get_path_to(n));
            if (original != nullptr && original->get_owner() == source_owner)
                subtree.push_back(n);
        }
        for (int64_t i = 0; i < n->get_child_count(); ++i)
            collect(n->get_child(i));
    };
    collect(duplicated);
    attach_node(parent, duplicated, subtree, root, "Duplicate Node");
    return node_result(duplicated, root);
}

proto::NodeCreateResult rename_node(const proto::NodeRenameRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    const std::string new_name = trim(req.new_name);
    if (new_name.empty())
        fail("New node name may not be empty");
    Node *node = node_at(path, root);
    ensure_instance_edit_will_save(node, root);

    UndoAction action("Rename Node", root);
    action->add_do_method(node, "set_name", to_godot(new_name));
    action->add_undo_method(node, "set_name", String(node->get_name()));
    action.commit();
    mark_unsaved();
    return node_result(node, root);
}

proto::NodeCreateResult move_node(const proto::NodeMoveRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    Node *node = node_at(path, root);
    ensure_instance_edit_will_save(node, root);
    if (node == root)
        fail("Cannot move the scene root node");
    Node *current_parent = node->get_parent();
    if (current_parent == nullptr)
        fail("Node has no parent: " + path);
    const int32_t old_index = node->get_index(false);

    const std::string new_path = trim(req.new_path.value_or(""));
    if (!new_path.empty()) {
        Node *new_parent = node_at(new_path, root, "target parent node path");
        ensure_instance_edit_will_save(new_parent, root);
        if (node == new_parent || node->is_ancestor_of(new_parent))
            fail("Cannot move a node into itself or one of its descendants");
        const int32_t position = child_insert_index(req.index, new_parent, true);
        // Node.reparent keeps the global transform and the owners of the subtree.
        UndoAction action("Reparent Node", root);
        action->add_do_method(node, "reparent", new_parent, true);
        action->add_do_method(new_parent, "move_child", node, position);
        action->add_undo_method(node, "reparent", current_parent, true);
        action->add_undo_method(current_parent, "move_child", node, old_index);
        action.commit();
        mark_unsaved();
        return node_result(node, root);
    }
    if (!req.index)
        fail("Provide either a new path or an index");
    const int32_t position = child_insert_index(req.index, current_parent, false);
    UndoAction action("Move Node", root);
    action->add_do_method(current_parent, "move_child", node, position);
    action->add_undo_method(current_parent, "move_child", node, old_index);
    action.commit();
    mark_unsaved();
    return node_result(node, root);
}

proto::NodeCreateResult create_node(const proto::NodeCreateRequest &req) {
    Node *root = edited_scene_root();
    const auto [parent_path, node_name] = split_creation_path(req.path);
    Node *parent = node_at(parent_path, root, "parent node path");
    ensure_instance_edit_will_save(parent, root);

    const std::string type = trim(req.type.value_or(""));
    const std::string scene_type = trim(req.scene_type.value_or(""));
    if (type.empty() == scene_type.empty())
        fail("Provide exactly one of type or sceneType");

    Node *node = nullptr;
    if (!type.empty()) {
        ClassDBSingleton *classdb = ClassDBSingleton::get_singleton();
        const StringName cls = to_godot(type);
        if (!classdb->class_exists(cls))
            fail("Unknown Godot type '" + type + "'");
        if (type == "AnimationMixer" || !classdb->can_instantiate(cls))
            fail("Could not instantiate type '" + type + "'");
        Object *object = classdb->instantiate(cls);
        node = Object::cast_to<Node>(object);
        if (node == nullptr) {
            if (object != nullptr && !Object::cast_to<RefCounted>(object))
                memdelete(object);
            fail("Could not instantiate type '" + type + "'");
        }
    } else {
        Ref<PackedScene> packed = ResourceLoader::get_singleton()->load(to_godot(scene_type));
        if (packed.is_null())
            fail("Could not load scene '" + scene_type + "'");
        node = packed->instantiate(PackedScene::GEN_EDIT_STATE_INSTANCE);
        if (node == nullptr)
            fail("Could not instantiate scene '" + scene_type + "'");
    }
    node->set_name(to_godot(node_name));
    // An instanced scene keeps the owners inside it; only its root joins the scene.
    attach_node(parent, node, {node}, root, "Create Node");
    return node_result(node, root);
}

proto::NodeTransformResult transform_2d(const proto::NodeTransform2DRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    Node *node = node_at(path, root);
    if (Object::cast_to<Node2D>(node) == nullptr)
        fail("Node at " + path + " is not a Node2D");
    if (req.rotation && req.rotation_radians)
        fail("Provide only one of rotation or rotationRadians");
    std::vector<std::pair<std::string, Variant>> changes;
    if (req.position)
        changes.emplace_back("position", parse_vector2(*req.position, "position"));
    if (req.rotation)
        changes.emplace_back("rotation_degrees", parse_double(*req.rotation, "rotation"));
    if (req.rotation_radians)
        changes.emplace_back("rotation", parse_double(*req.rotation_radians, "rotationRadians"));
    if (req.scale)
        changes.emplace_back("scale", parse_vector2(*req.scale, "scale"));
    if (req.skew)
        changes.emplace_back("skew", parse_double(*req.skew, "skew"));
    if (changes.empty())
        fail("Provide at least one transform value");
    apply_property_changes(node, root, changes, "Set Node2D transform");
    return transform_result(node, root);
}

proto::NodeTransformResult transform_3d(const proto::NodeTransform3DRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path, "");
    Node *node = node_at(path, root);
    if (Object::cast_to<Node3D>(node) == nullptr)
        fail("Node at " + path + " is not a Node3D");
    const int rotations = int(bool(req.rotation)) + int(bool(req.rotation_radians)) +
                          int(bool(req.rotation_quaternion)) + int(bool(req.rotation_basis));
    if (rotations > 1)
        fail("Provide only one of rotation, rotationRadians, rotationQuaternion, or rotationBasis");

    std::vector<std::pair<std::string, Variant>> changes;
    if (req.position)
        changes.emplace_back("position", parse_vector3(*req.position, "position"));
    if (req.rotation) {
        changes.emplace_back("rotation_order", parse_euler_order(req.rotation_order));
        changes.emplace_back("rotation_degrees", parse_vector3(*req.rotation, "rotation"));
    } else if (req.rotation_radians) {
        changes.emplace_back("rotation_order", parse_euler_order(req.rotation_order));
        changes.emplace_back("rotation", parse_vector3(*req.rotation_radians, "rotationRadians"));
    } else if (req.rotation_quaternion) {
        changes.emplace_back("quaternion", parse_quaternion(*req.rotation_quaternion, "rotationQuaternion"));
    } else if (req.rotation_basis) {
        changes.emplace_back("basis", parse_basis(*req.rotation_basis, "rotationBasis"));
    } else if (req.rotation_order) {
        changes.emplace_back("rotation_order", parse_euler_order(req.rotation_order));
    }
    if (req.scale)
        changes.emplace_back("scale", parse_vector3(*req.scale, "scale"));
    changes.emplace_back("top_level", req.top_level);
    apply_property_changes(node, root, changes, "Set Node3D transform");
    return transform_result(node, root);
}

// ---------------------------------------------------------------------------
// fit-shape

/// The global AABB of the visual instances in a subtree.
std::optional<AABB> visual_bounds(Node3D *node) {
    std::optional<AABB> result;
    if (auto *visual = Object::cast_to<VisualInstance3D>(node))
        result = visual->get_global_transform().xform(visual->get_aabb());
    for (int64_t i = 0; i < node->get_child_count(); ++i) {
        auto *child = Object::cast_to<Node3D>(node->get_child(i));
        if (child == nullptr)
            continue;
        if (auto bounds = visual_bounds(child))
            result = result ? result->merge(*bounds) : *bounds;
    }
    return result;
}

/// True when `target` is an inline sub-resource owned by the edited scene
/// itself (empty path or `<edited_scene>::<id>`). Built-in shapes belonging to
/// another instanced scene (`res://other.tscn::<id>`) must not be mutated in
/// place because the edited scene will not save changes to them.
bool is_inline_in_edited_scene(Node *root, const Ref<Resource> &target) {
    if (target.is_null() || !target->is_built_in())
        return false;
    const String rpath = target->get_path();
    if (rpath.is_empty())
        return true;
    if (root == nullptr)
        return false;
    const String spath = root->get_scene_file_path();
    return !spath.is_empty() && rpath.begins_with(spath + String("::"));
}

bool shape_is_shared_in_scene(Node *root, Node *exclude, const Ref<Resource> &target) {
    if (root == nullptr || target.is_null())
        return false;
    bool shared = false;
    std::function<void(Node *)> walk = [&](Node *n) {
        if (shared || n == nullptr)
            return;
        if (n != exclude) {
            if (auto *cs2 = Object::cast_to<CollisionShape2D>(n); cs2 && cs2->get_shape().ptr() == target.ptr()) {
                shared = true;
                return;
            }
            if (auto *cs3 = Object::cast_to<CollisionShape3D>(n); cs3 && cs3->get_shape().ptr() == target.ptr()) {
                shared = true;
                return;
            }
        }
        for (int64_t i = 0; i < n->get_child_count(); ++i)
            walk(n->get_child(i));
    };
    walk(root);
    return shared;
}

/// nodeFitShape: fits a CollisionShape2D/3D (box/sphere/capsule/cylinder in 3D;
/// rectangle/circle/capsule in 2D) as one undo action.
proto::NodeFitShapeResult fit_shape(const proto::NodeFitShapeRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.node_path, "");
    Node *node = node_at(path, root);
    ensure_instance_edit_will_save(node, root);
    Node *parent = node->get_parent();
    if (parent == nullptr)
        fail("The collision shape needs a parent");
    std::vector<Node *> sources;
    if (req.source_path && !req.source_path->empty()) {
        sources.push_back(node_at(normalized_path(req.source_path, ""), root));
    } else {
        for (int64_t i = 0; i < parent->get_child_count(); ++i) {
            if (parent->get_child(i) != node)
                sources.push_back(parent->get_child(i));
        }
    }
    const double padding = std::max(0.0, req.padding);
    const std::string requested_kind = to_std(to_godot(trim(req.shape_type.value_or(""))).to_lower());
    proto::NodeFitShapeResult result;
    result.node_path = req.node_path;

    if (auto *shape2d = Object::cast_to<CollisionShape2D>(node)) {
        const std::string kind = requested_kind.empty() ? "rectangle" : requested_kind;
        if (kind != "rectangle" && kind != "circle" && kind != "capsule")
            fail("Unknown 2D --shape '" + kind + "'; use rectangle, circle, or capsule");
        auto *parent2d = Object::cast_to<Node2D>(parent);
        if (parent2d == nullptr)
            fail("The CollisionShape2D parent must be a Node2D");
        std::optional<Rect2> merged;
        for (Node *source : sources) {
            const std::string source_path = editor_path(root, source);
            auto *item = Object::cast_to<CanvasItem>(source);
            if (item == nullptr) {
                result.warnings.push_back("Skipped " + source_path + ": the node is not a CanvasItem.");
                continue;
            }
            Rect2 local;
            if (auto *sprite = Object::cast_to<Sprite2D>(source))
                local = sprite->get_rect();
            else if (auto *control = Object::cast_to<Control>(source))
                local = Rect2(Vector2(), control->get_size());
            else {
                result.warnings.push_back("Skipped " + source_path +
                                          ": only Sprite2D and Control bounds are supported in 2D.");
                continue;
            }
            const Transform2D to_parent = parent2d->get_global_transform().affine_inverse() * item->get_global_transform();
            const Vector2 corners[] = {local.position, Vector2(local.get_end().x, local.position.y),
                                       Vector2(local.position.x, local.get_end().y), local.get_end()};
            Rect2 rect(to_parent.xform(corners[0]), Vector2());
            for (int i = 1; i < 4; ++i)
                rect = rect.expand(to_parent.xform(corners[i]));
            merged = merged ? merged->merge(rect) : rect;
            result.sources.push_back(source_path);
        }
        if (!merged)
            fail("No Sprite2D or Control siblings to fit; pass --source");
        const Vector2 size(merged->size.x + padding * 2, merged->size.y + padding * 2);
        const Vector2 center = merged->position + merged->size / 2;
        Ref<Shape2D> existing = shape2d->get_shape();
        const bool can_reuse =
            is_inline_in_edited_scene(root, existing) && !shape_is_shared_in_scene(root, shape2d, existing);

        UndoAction action("Fit Collision Shape", root);
        bool created = true;
        if (kind == "rectangle") {
            result.shape_type = "RectangleShape2D";
            result.size = {size.x, size.y};
            result.dimensions = {{"size_x", size.x}, {"size_y", size.y}};
            if (can_reuse && Object::cast_to<RectangleShape2D>(existing.ptr()) != nullptr) {
                auto *rect_shape = Object::cast_to<RectangleShape2D>(existing.ptr());
                action->add_do_property(rect_shape, "size", size);
                action->add_undo_property(rect_shape, "size", rect_shape->get_size());
                created = false;
            } else {
                Ref<RectangleShape2D> shape;
                shape.instantiate();
                shape->set_size(size);
                action->add_do_property(shape2d, "shape", shape);
                action->add_undo_property(shape2d, "shape", existing);
            }
        } else if (kind == "circle") {
            const double radius = std::max(size.x, size.y) * 0.5;
            result.shape_type = "CircleShape2D";
            result.size = {radius};
            result.dimensions = {{"radius", radius}};
            if (can_reuse && Object::cast_to<CircleShape2D>(existing.ptr()) != nullptr) {
                auto *circle = Object::cast_to<CircleShape2D>(existing.ptr());
                action->add_do_property(circle, "radius", radius);
                action->add_undo_property(circle, "radius", circle->get_radius());
                created = false;
            } else {
                Ref<CircleShape2D> shape;
                shape.instantiate();
                shape->set_radius(static_cast<real_t>(radius));
                action->add_do_property(shape2d, "shape", shape);
                action->add_undo_property(shape2d, "shape", existing);
            }
        } else {
            const double radius = size.x * 0.5;
            const double height = std::max(static_cast<double>(size.y), radius * 2.0);
            result.shape_type = "CapsuleShape2D";
            result.size = {radius, height};
            result.dimensions = {{"radius", radius}, {"height", height}};
            if (can_reuse && Object::cast_to<CapsuleShape2D>(existing.ptr()) != nullptr) {
                auto *cap = Object::cast_to<CapsuleShape2D>(existing.ptr());
                action->add_do_property(cap, "radius", radius);
                action->add_do_property(cap, "height", height);
                action->add_undo_property(cap, "radius", cap->get_radius());
                action->add_undo_property(cap, "height", cap->get_height());
                created = false;
            } else {
                Ref<CapsuleShape2D> shape;
                shape.instantiate();
                shape->set_radius(static_cast<real_t>(radius));
                shape->set_height(static_cast<real_t>(height));
                action->add_do_property(shape2d, "shape", shape);
                action->add_undo_property(shape2d, "shape", existing);
            }
        }
        action->add_do_property(shape2d, "position", center);
        action->add_undo_property(shape2d, "position", shape2d->get_position());
        action.commit();
        mark_unsaved();
        result.position = {center.x, center.y};
        result.shape_created = created;
        return result;
    }
    if (auto *shape3d = Object::cast_to<CollisionShape3D>(node)) {
        const std::string kind = requested_kind.empty() ? "box" : requested_kind;
        if (kind != "box" && kind != "sphere" && kind != "capsule" && kind != "cylinder")
            fail("Unknown 3D --shape '" + kind + "'; use box, sphere, capsule, or cylinder");
        auto *parent3d = Object::cast_to<Node3D>(parent);
        if (parent3d == nullptr)
            fail("The CollisionShape3D parent must be a Node3D");
        std::optional<AABB> merged;
        for (Node *source : sources) {
            const std::string source_path = editor_path(root, source);
            auto *source3d = Object::cast_to<Node3D>(source);
            if (source3d == nullptr) {
                result.warnings.push_back("Skipped " + source_path + ": the node is not a Node3D.");
                continue;
            }
            auto bounds = visual_bounds(source3d);
            if (!bounds) {
                result.warnings.push_back("Skipped " + source_path +
                                          ": no visual bounds were found. If this is an instanced model, enable "
                                          "Editable Children or pass --source with a visual descendant.");
                continue;
            }
            merged = merged ? merged->merge(*bounds) : *bounds;
            result.sources.push_back(source_path);
        }
        if (!merged)
            fail("No visual siblings to fit; pass --source");
        const Transform3D inverse = parent3d->get_global_transform().affine_inverse();
        const real_t inf = std::numeric_limits<real_t>::max();
        Vector3 lo(inf, inf, inf), hi(-inf, -inf, -inf);
        for (int xi = 0; xi <= 1; ++xi) {
            for (int yi = 0; yi <= 1; ++yi) {
                for (int zi = 0; zi <= 1; ++zi) {
                    const Vector3 corner =
                        merged->position + Vector3(xi * merged->size.x, yi * merged->size.y, zi * merged->size.z);
                    const Vector3 local = inverse.xform(corner);
                    lo = Vector3(std::min(lo.x, local.x), std::min(lo.y, local.y), std::min(lo.z, local.z));
                    hi = Vector3(std::max(hi.x, local.x), std::max(hi.y, local.y), std::max(hi.z, local.z));
                }
            }
        }
        const Vector3 size(hi.x - lo.x + padding * 2, hi.y - lo.y + padding * 2, hi.z - lo.z + padding * 2);
        const Vector3 center = (lo + hi) / 2;
        Ref<Shape3D> existing = shape3d->get_shape();
        const bool can_reuse =
            is_inline_in_edited_scene(root, existing) && !shape_is_shared_in_scene(root, shape3d, existing);

        UndoAction action("Fit Collision Shape", root);
        bool created = true;
        if (kind == "box") {
            result.shape_type = "BoxShape3D";
            result.size = {size.x, size.y, size.z};
            result.dimensions = {{"size_x", size.x}, {"size_y", size.y}, {"size_z", size.z}};
            if (can_reuse && Object::cast_to<BoxShape3D>(existing.ptr()) != nullptr) {
                auto *box = Object::cast_to<BoxShape3D>(existing.ptr());
                action->add_do_property(box, "size", size);
                action->add_undo_property(box, "size", box->get_size());
                created = false;
            } else {
                Ref<BoxShape3D> shape;
                shape.instantiate();
                shape->set_size(size);
                action->add_do_property(shape3d, "shape", shape);
                action->add_undo_property(shape3d, "shape", existing);
            }
        } else if (kind == "sphere") {
            const double radius = std::max({size.x, size.y, size.z}) * 0.5;
            result.shape_type = "SphereShape3D";
            result.size = {radius};
            result.dimensions = {{"radius", radius}};
            if (can_reuse && Object::cast_to<SphereShape3D>(existing.ptr()) != nullptr) {
                auto *sphere = Object::cast_to<SphereShape3D>(existing.ptr());
                action->add_do_property(sphere, "radius", radius);
                action->add_undo_property(sphere, "radius", sphere->get_radius());
                created = false;
            } else {
                Ref<SphereShape3D> shape;
                shape.instantiate();
                shape->set_radius(static_cast<real_t>(radius));
                action->add_do_property(shape3d, "shape", shape);
                action->add_undo_property(shape3d, "shape", existing);
            }
        } else if (kind == "capsule") {
            const double radius = std::max(size.x, size.z) * 0.5;
            const double height = std::max(static_cast<double>(size.y), radius * 2.0);
            result.shape_type = "CapsuleShape3D";
            result.size = {radius, height};
            result.dimensions = {{"radius", radius}, {"height", height}};
            if (can_reuse && Object::cast_to<CapsuleShape3D>(existing.ptr()) != nullptr) {
                auto *cap = Object::cast_to<CapsuleShape3D>(existing.ptr());
                action->add_do_property(cap, "radius", radius);
                action->add_do_property(cap, "height", height);
                action->add_undo_property(cap, "radius", cap->get_radius());
                action->add_undo_property(cap, "height", cap->get_height());
                created = false;
            } else {
                Ref<CapsuleShape3D> shape;
                shape.instantiate();
                shape->set_radius(static_cast<real_t>(radius));
                shape->set_height(static_cast<real_t>(height));
                action->add_do_property(shape3d, "shape", shape);
                action->add_undo_property(shape3d, "shape", existing);
            }
        } else {
            const double radius = std::max(size.x, size.z) * 0.5;
            const double height = size.y;
            result.shape_type = "CylinderShape3D";
            result.size = {radius, height};
            result.dimensions = {{"radius", radius}, {"height", height}};
            if (can_reuse && Object::cast_to<CylinderShape3D>(existing.ptr()) != nullptr) {
                auto *cyl = Object::cast_to<CylinderShape3D>(existing.ptr());
                action->add_do_property(cyl, "radius", radius);
                action->add_do_property(cyl, "height", height);
                action->add_undo_property(cyl, "radius", cyl->get_radius());
                action->add_undo_property(cyl, "height", cyl->get_height());
                created = false;
            } else {
                Ref<CylinderShape3D> shape;
                shape.instantiate();
                shape->set_radius(static_cast<real_t>(radius));
                shape->set_height(static_cast<real_t>(height));
                action->add_do_property(shape3d, "shape", shape);
                action->add_undo_property(shape3d, "shape", existing);
            }
        }
        action->add_do_property(shape3d, "position", center);
        action->add_undo_property(shape3d, "position", shape3d->get_position());
        action.commit();
        mark_unsaved();
        result.position = {center.x, center.y, center.z};
        result.shape_created = created;
        return result;
    }
    fail("Node at " + req.node_path + " is not a CollisionShape2D or CollisionShape3D");
}

// ---------------------------------------------------------------------------
// Generate collision bodies for MeshInstance3D nodes

constexpr const char *kGeneratedColliderMeta = "_xogot_generated_collider";
constexpr int64_t kMaxTrimeshTriangles = 20000;

std::string body_class_for(const std::string &kind) {
    if (kind == "static")
        return "StaticBody3D";
    if (kind == "rigid")
        return "RigidBody3D";
    if (kind == "area")
        return "Area3D";
    if (kind == "character")
        return "CharacterBody3D";
    if (kind == "animatable")
        return "AnimatableBody3D";
    fail("Unknown --body '" + kind + "'; use static, rigid, area, character, or animatable");
}

CollisionObject3D *instantiate_body(const std::string &kind) {
    if (kind == "static")
        return memnew(StaticBody3D);
    if (kind == "rigid")
        return memnew(RigidBody3D);
    if (kind == "area")
        return memnew(Area3D);
    if (kind == "character")
        return memnew(CharacterBody3D);
    if (kind == "animatable")
        return memnew(AnimatableBody3D);
    fail("Unknown --body '" + kind + "'");
}

std::pair<Ref<Shape3D>, Vector3> build_mesh_collider_shape(const Ref<Mesh> &mesh, const std::string &kind) {
    const AABB aabb = mesh->get_aabb();
    const Vector3 center = aabb.get_center();
    const Vector3 size = aabb.size;
    if (kind == "trimesh") {
        const PackedVector3Array faces = mesh->get_faces();
        const int64_t tris = faces.size() / 3;
        if (tris == 0)
            fail("Mesh has no faces to build a trimesh collider");
        if (tris > kMaxTrimeshTriangles)
            fail("Mesh has " + std::to_string(tris) + " triangles (limit " + std::to_string(kMaxTrimeshTriangles) +
                 " for trimesh); use convex or a primitive shape");
        Ref<ConcavePolygonShape3D> shape;
        shape.instantiate();
        shape->set_faces(faces);
        return {shape, Vector3()};
    }
    if (kind == "convex") {
        Ref<Shape3D> shape = mesh->create_convex_shape();
        if (shape.is_null())
            fail("Could not generate a convex collision shape from mesh");
        return {shape, Vector3()};
    }
    if (kind == "box") {
        Ref<BoxShape3D> shape;
        shape.instantiate();
        shape->set_size(size);
        return {shape, center};
    }
    if (kind == "sphere") {
        Ref<SphereShape3D> shape;
        shape.instantiate();
        shape->set_radius(static_cast<real_t>(std::max({size.x, size.y, size.z}) * 0.5));
        return {shape, center};
    }
    if (kind == "capsule") {
        const double radius = std::max(size.x, size.z) * 0.5;
        Ref<CapsuleShape3D> shape;
        shape.instantiate();
        shape->set_radius(static_cast<real_t>(radius));
        shape->set_height(static_cast<real_t>(std::max(static_cast<double>(size.y), radius * 2.0)));
        return {shape, center};
    }
    if (kind == "cylinder") {
        const double radius = std::max(size.x, size.z) * 0.5;
        Ref<CylinderShape3D> shape;
        shape.instantiate();
        shape->set_radius(static_cast<real_t>(radius));
        shape->set_height(static_cast<real_t>(size.y));
        return {shape, center};
    }
    fail("Unknown --shape '" + kind + "'; use trimesh, convex, box, sphere, capsule, or cylinder");
}

proto::NodeGenerateCollisionResult generate_collision(const proto::NodeGenerateCollisionRequest &req) {
    if (req.refresh && (req.body.has_value() || req.shape.has_value()))
        fail("--refresh keeps the stored body and shape; do not pass --body or --shape");
    const std::string req_body = to_std(to_godot(trim(req.body.value_or(""))).to_lower());
    const std::string req_shape = to_std(to_godot(trim(req.shape.value_or(""))).to_lower());
    if (!req_body.empty())
        body_class_for(req_body);
    if (!req_shape.empty() && req_shape != "trimesh" && req_shape != "convex" && req_shape != "box" &&
        req_shape != "sphere" && req_shape != "capsule" && req_shape != "cylinder")
        fail("Unknown --shape '" + req_shape + "'; use trimesh, convex, box, sphere, capsule, or cylinder");

    Node *root = edited_scene_root();
    Node *target = node_at(normalized_path(req.node_path, ""), root);
    std::vector<MeshInstance3D *> meshes;
    std::function<void(Node *)> collect = [&](Node *n) {
        if (n == nullptr)
            return;
        if (auto *mi = Object::cast_to<MeshInstance3D>(n))
            meshes.push_back(mi);
        if (req.recursive) {
            for (int64_t i = 0; i < n->get_child_count(); ++i)
                collect(n->get_child(i));
        }
    };
    collect(target);
    if (meshes.empty())
        fail(req.recursive ? "No MeshInstance3D nodes found under " + req.node_path
                           : "Node at " + req.node_path +
                                 " is not a MeshInstance3D (pass --recursive to search descendants)");

    proto::NodeGenerateCollisionResult res;
    res.node_path = editor_path(root, target);
    res.undoable = true;

    struct WorkItem {
        MeshInstance3D *mi = nullptr;
        CollisionObject3D *existing_body = nullptr;
        CollisionShape3D *existing_shape_node = nullptr;
        std::string body_kind;
        std::string shape_kind;
        Ref<Shape3D> new_shape;
        Vector3 shape_offset;
        std::string status;
    };
    std::vector<WorkItem> items;
    for (MeshInstance3D *mi : meshes) {
        const std::string mpath = editor_path(root, mi);
        Ref<Mesh> mesh = mi->get_mesh();
        if (mesh.is_null()) {
            res.warnings.push_back("Skipped " + mpath + ": MeshInstance3D has no mesh");
            continue;
        }
        CollisionObject3D *gen_body = nullptr;
        for (int64_t i = 0; i < mi->get_child_count(); ++i) {
            if (auto *co = Object::cast_to<CollisionObject3D>(mi->get_child(i));
                co != nullptr && co->has_meta(kGeneratedColliderMeta)) {
                gen_body = co;
                break;
            }
        }
        if (req.refresh && gen_body == nullptr)
            continue;

        std::string stored_body = "static";
        std::string stored_shape;
        if (gen_body != nullptr) {
            const Variant meta = gen_body->get_meta(kGeneratedColliderMeta);
            if (meta.get_type() == Variant::DICTIONARY) {
                const Dictionary d = meta;
                stored_body = to_std(String(d.get("body", "static")));
                stored_shape = to_std(String(d.get("shape", "")));
            }
        }
        const std::string body_kind = req.refresh ? stored_body : (req_body.empty() ? "static" : req_body);
        const std::string default_shape = (body_kind == "rigid" || body_kind == "character") ? "convex" : "trimesh";
        const std::string shape_kind =
            req.refresh ? (stored_shape.empty() ? default_shape : stored_shape)
                        : (req_shape.empty() ? default_shape : req_shape);
        if (shape_kind == "trimesh" && (body_kind == "rigid" || body_kind == "character"))
            fail("A trimesh shape cannot move with a " + body_kind + " body; use convex or a primitive shape");

        Ref<Shape3D> built_shape;
        Vector3 offset;
        try {
            ensure_instance_edit_will_save(mi, root);
            auto built = build_mesh_collider_shape(mesh, shape_kind);
            built_shape = std::move(built.first);
            offset = built.second;
        } catch (const RpcError &e) {
            if (!req.recursive)
                throw;
            res.warnings.push_back("Skipped " + mpath + ": " + e.what());
            continue;
        }
        WorkItem w;
        w.mi = mi;
        w.existing_body = gen_body;
        w.body_kind = body_kind;
        w.shape_kind = shape_kind;
        w.new_shape = built_shape;
        w.shape_offset = offset;
        if (gen_body == nullptr) {
            w.status = "created";
        } else if (to_std(gen_body->get_class()) == body_class_for(body_kind)) {
            w.status = "updated";
            for (int64_t i = 0; i < gen_body->get_child_count(); ++i) {
                if (auto *cs = Object::cast_to<CollisionShape3D>(gen_body->get_child(i))) {
                    w.existing_shape_node = cs;
                    break;
                }
            }
            if (w.existing_shape_node == nullptr)
                w.status = "replaced";
        } else {
            w.status = "replaced";
        }
        items.push_back(std::move(w));
    }

    if (items.empty())
        return res;

    UndoAction action("Generate Collision", root);
    for (auto &w : items) {
        Dictionary meta;
        meta["body"] = to_godot(w.body_kind);
        meta["shape"] = to_godot(w.shape_kind);
        const std::string mpath = editor_path(root, w.mi);
        const std::string bcls = body_class_for(w.body_kind);
        const std::string scls = to_std(w.new_shape->get_class());
        std::string bpath;
        if (w.status == "updated") {
            action->add_do_property(w.existing_shape_node, "shape", w.new_shape);
            action->add_do_property(w.existing_shape_node, "position", w.shape_offset);
            action->add_do_method(w.existing_body, "set_meta", String(kGeneratedColliderMeta), meta);
            action->add_undo_property(w.existing_shape_node, "shape", w.existing_shape_node->get_shape());
            action->add_undo_property(w.existing_shape_node, "position", w.existing_shape_node->get_position());
            action->add_undo_method(w.existing_body, "set_meta", String(kGeneratedColliderMeta),
                                    w.existing_body->get_meta(kGeneratedColliderMeta));
            bpath = editor_path(root, w.existing_body);
        } else {
            if (w.existing_body != nullptr) {
                std::vector<Node *> owned;
                owned_nodes(w.existing_body, root, owned);
                const int32_t old_idx = w.existing_body->get_index();
                action->add_do_method(w.mi, "remove_child", w.existing_body);
                action->add_undo_method(w.mi, "add_child", w.existing_body);
                action->add_undo_method(w.mi, "move_child", w.existing_body, old_idx);
                for (Node *o : owned)
                    action->add_undo_method(o, "set_owner", root);
                action->add_undo_reference(w.existing_body);
            }
            CollisionObject3D *body = instantiate_body(w.body_kind);
            const std::string bname = to_std(String(w.mi->get_name())) + "Collider";
            body->set_name(to_godot(bname));
            body->set_meta(kGeneratedColliderMeta, meta);
            CollisionShape3D *cs = memnew(CollisionShape3D);
            cs->set_name("CollisionShape3D");
            cs->set_shape(w.new_shape);
            cs->set_position(w.shape_offset);
            body->add_child(cs);
            action->add_do_method(w.mi, "add_child", body, true);
            action->add_do_method(body, "set_owner", root);
            action->add_do_method(cs, "set_owner", root);
            action->add_do_reference(body);
            action->add_undo_method(w.mi, "remove_child", body);
            bpath = (mpath == "/" ? "" : mpath) + "/" + bname;
        }
        res.colliders.push_back({mpath, bpath, bcls, w.shape_kind, scls, w.status});
    }
    action.commit();
    mark_unsaved();
    return res;
}

} // namespace

void register_node_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::nodePropertyList>(list_properties);
    d.on<proto::method::nodeGetProperties>(get_properties);
    d.on<proto::method::nodeSetProperty>(set_property);
    d.on<proto::method::nodeArrayAppend>([](const proto::NodeArrayAppendRequest &req) {
        const Variant value = parse_variant(req.value, "value");
        return mutate_array(req.path, req.property_name, "Append array property " + req.property_name,
                            [&](Array &array) { array.append(value); });
    });
    d.on<proto::method::nodeArrayRemove>([](const proto::NodeArrayRemoveRequest &req) {
        if (req.index.has_value() == req.value.has_value())
            fail("Provide exactly one of index or value");
        const std::string action = "Remove array property " + req.property_name;
        if (req.index) {
            const std::int64_t index = *req.index;
            return mutate_array(req.path, req.property_name, action, [&](Array &array) {
                const int64_t size = array.size();
                if (index < 0 || index >= size)
                    fail("Array index " + std::to_string(index) + " is out of range 0..<" + std::to_string(size));
                array.remove_at(index);
            });
        }
        const Variant value = parse_variant(*req.value, "value");
        return mutate_array(req.path, req.property_name, action, [&](Array &array) {
            for (int64_t i = 0; i < array.size(); ++i) {
                if (array[i] == value) {
                    array.remove_at(i);
                    return;
                }
            }
            fail("Array value was not found");
        });
    });
    d.on<proto::method::nodeGroupsSet>(set_groups);
    d.on<proto::method::nodeDelete>(delete_node);
    d.on<proto::method::nodeDuplicate>(duplicate_node);
    d.on<proto::method::nodeRename>(rename_node);
    d.on<proto::method::nodeMove>(move_node);
    d.on<proto::method::nodeCreate>(create_node);
    d.on<proto::method::nodeTransform2D>(transform_2d);
    d.on<proto::method::nodeTransform3D>(transform_3d);
    d.on<proto::method::nodeFitShape>(fit_shape);
    d.on<proto::method::nodeGenerateCollision>(generate_collision);
}

} // namespace xo
