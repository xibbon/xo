// ui, theme, material, particles, camera, audio and csg requests (port of
// Xogot/Mac/XogotRemoteControl+Workflows.swift).
//
// The Swift server makes a workflow from many primitive requests, and each
// primitive is one undo action. Here each request that changes the scene is
// ONE undo action, so `xo editor undo` and a batch rollback remove all of it.
// A new node gets its properties before the action adds it to the scene. A
// value that does not parse stops the request before the scene changes.
//
// Theme and material files are saved to disk. These changes are not in the
// undo history (the same as Swift).
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <set>

#include <godot_cpp/classes/audio_stream.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/camera2d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/style_box_texture.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../game_automation.hpp"
#include "../resource_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

using Props = std::map<std::string, std::string>;

// ---------------------------------------------------------------------------
// Text helpers

std::string lower(std::string s) {
    for (auto &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// Lower case, with "-" changed to "_".
std::string key_of(const std::string &raw) {
    std::string s = lower(trim(raw));
    std::replace(s.begin(), s.end(), '-', '_');
    return s;
}

/// A number as a Godot literal. A value without a fraction keeps ".0", so it
/// parses as a float (the same as Swift String(Double)).
std::string num(double v) {
    std::string s = shortest_double(v);
    if (s.find_first_of(".eEn") == std::string::npos)
        s += ".0";
    return s;
}

std::string vec2(double x, double y) { return "Vector2(" + num(x) + ", " + num(y) + ")"; }
std::string vec3(double x, double y, double z) { return "Vector3(" + num(x) + ", " + num(y) + ", " + num(z) + ")"; }

/// The text literal of a string (workflowStringLiteral).
std::string string_literal(const std::string &text) { return variant_text(Variant(to_godot(text))); }

/// workflowColor: "#rrggbb[aa]", "r,g,b[,a]", or a Color(...) literal.
Color workflow_color(const std::string &text) {
    const std::string t = trim(text);
    const String g = to_godot(t);
    if ((!t.empty() && t[0] == '#') || Color::html_is_valid(g)) {
        if (!Color::html_is_valid(g))
            fail("Invalid color '" + text + "'");
        return Color::html(g);
    }
    const Variant v = UtilityFunctions::str_to_var(g);
    if (v.get_type() == Variant::COLOR)
        return v;
    std::vector<double> parts;
    std::size_t start = 0;
    bool ok = true;
    while (true) {
        const std::size_t comma = t.find(',', start);
        const std::string part = trim(t.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        char *end = nullptr;
        const double d = std::strtod(part.c_str(), &end);
        if (part.empty() || end != part.c_str() + part.size())
            ok = false;
        else
            parts.push_back(d);
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    if (ok && (parts.size() == 3 || parts.size() == 4))
        return Color(parts[0], parts[1], parts[2], parts.size() == 4 ? parts[3] : 1.0);
    fail("Invalid color '" + text + "'; use #rrggbb, r,g,b[,a], or Color(...)");
}

// ---------------------------------------------------------------------------
// Scene and nodes

void mark_unsaved() { EditorInterface::get_singleton()->mark_scene_as_unsaved(); }

/// workflowNode: the scene root and the node at `path`.
std::pair<Node *, Node *> workflow_node(const std::string &path) {
    Node *root = edited_scene_root();
    const std::string p = trim(path);
    Node *node = resolve_node(p, root);
    if (node == nullptr)
        fail("Could not resolve node path: " + p);
    return {root, node};
}

/// workflowChildPath: "/Parent" + "/" + name.
std::string child_path(const std::string &parent, const std::string &name) {
    const std::string p = trim(parent);
    return p == "/" || p.empty() ? "/" + name : p + "/" + name;
}

/// Deletes a node that is not in the scene yet, unless release() was called.
class NewNode {
public:
    explicit NewNode(Node *node) : node_(node) {}
    ~NewNode() {
        if (node_ != nullptr)
            memdelete(node_);
    }
    NewNode(const NewNode &) = delete;
    NewNode &operator=(const NewNode &) = delete;
    Node *get() const { return node_; }
    Node *operator->() const { return node_; }
    Node *release() {
        Node *n = node_;
        node_ = nullptr;
        return n;
    }

private:
    Node *node_;
};

Node *instantiate_node(const std::string &type) {
    ClassDBSingleton *classdb = ClassDBSingleton::get_singleton();
    const StringName cls = to_godot(type);
    if (!classdb->class_exists(cls))
        fail("Unknown Godot type '" + type + "'");
    if (!classdb->can_instantiate(cls))
        fail("Could not instantiate type '" + type + "'");
    Object *object = classdb->instantiate(cls);
    Node *node = Object::cast_to<Node>(object);
    if (node == nullptr) {
        if (object != nullptr && !Object::cast_to<RefCounted>(object))
            memdelete(object);
        fail("Could not instantiate type '" + type + "'");
    }
    return node;
}

// ---------------------------------------------------------------------------
// Properties

std::vector<Dictionary> property_infos(Object *object) {
    std::vector<Dictionary> out;
    const TypedArray<Dictionary> list = object->get_property_list();
    for (int64_t i = 0; i < list.size(); ++i)
        out.push_back(list[i]);
    return out;
}

/// The first public property (no "_" prefix) with this name, or an empty dictionary.
Dictionary find_property(Object *object, const std::string &name) {
    const String n = to_godot(name);
    for (const Dictionary &info : property_infos(object)) {
        if (String(info["name"]) == n)
            return info;
    }
    return Dictionary();
}

bool has_property(Object *object, const std::string &name) { return !find_property(object, name).is_empty(); }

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

/// Parses a node property value with the rules of `node property set`.
Variant node_value(Object *node, const std::string &name, const std::string &raw) {
    if (!has_property(node, name))
        fail("Unknown property name '" + name + "'");
    Variant value;
    try {
        value = parse_variant(raw, "property");
    } catch (const RpcError &) {
        fail("Could not parse property value '" + raw + "'");
    }
    res::check_assignable(value, node->get(to_godot(name)), name, node);
    return value;
}

/// Parses a value for a sub-resource property (workflowSetObjectProperties).
Variant object_value(Object *object, const std::string &name, const std::string &raw) {
    if (!has_property(object, name))
        fail(to_std(object->get_class()) + " has no property '" + name + "'");
    return parse_variant(raw, name);
}

/// One property change of an undo action.
struct Change {
    Object *object;
    std::string name;
    Variant value;
    Variant old;
};

/// Parses node property changes. Returns the sorted property names.
std::vector<std::string> plan_node_changes(Node *node, const Props &props, std::vector<Change> &changes) {
    std::vector<std::string> names;
    for (const auto &[name, raw] : props) {
        const Variant value = node_value(node, name, raw);
        changes.push_back({node, name, value, node->get(to_godot(name))});
        names.push_back(name);
    }
    return names;
}

void add_changes(UndoAction &action, const std::vector<Change> &changes) {
    for (const Change &c : changes)
        action->add_do_property(c.object, to_godot(c.name), c.value);
    for (const Change &c : changes)
        action->add_undo_property(c.object, to_godot(c.name), c.old);
}

/// Sets properties on a node that is not in the scene yet. Returns the sorted names.
std::vector<std::string> set_new_node_properties(Node *node, const Props &props) {
    std::vector<std::string> names;
    for (const auto &[name, raw] : props) {
        node->set(to_godot(name), node_value(node, name, raw));
        names.push_back(name);
    }
    return names;
}

/// Adds a new node (and its subtree) under its parent in one undo action.
/// `extra` adds more do-steps that run after the node is in the scene.
void attach_new_node(Node *root, Node *parent, NewNode &node, const std::vector<Node *> &owned,
                     const std::string &action_name, const std::function<void(UndoAction &)> &extra = nullptr) {
    Node *n = node.release();
    UndoAction action(action_name, root);
    action->add_do_method(parent, "add_child", n, true);
    for (Node *o : owned)
        action->add_do_method(o, "set_owner", root);
    if (extra)
        extra(action);
    action->add_do_reference(n);
    action->add_undo_method(parent, "remove_child", n);
    action.commit();
    mark_unsaved();
}

/// The parent of a new node at "<parent>/<name>", checked as `node create` does.
std::pair<Node *, Node *> creation_parent(const std::string &parent_path, const std::string &name,
                                          std::string &node_name) {
    Node *root = edited_scene_root();
    const auto [parent_p, n] = split_creation_path(child_path(parent_path, name));
    Node *parent = resolve_node(parent_p, root);
    if (parent == nullptr)
        fail("Could not resolve parent node path: " + parent_p);
    ensure_instance_edit_will_save(parent, root);
    node_name = n;
    return {root, parent};
}

proto::WorkflowNodeResult node_result(Node *root, Node *node, std::vector<std::string> properties = {},
                                      std::vector<std::string> warnings = {}) {
    proto::WorkflowNodeResult r;
    r.path = editor_path(root, node);
    r.type = to_std(node->get_class());
    r.properties = std::move(properties);
    r.warnings = std::move(warnings);
    return r;
}

/// workflowCreateNode: a new node with properties, in one undo action.
proto::WorkflowNodeResult create_node(const std::string &parent_path, const std::string &name, const std::string &type,
                                      const Props &props,
                                      const std::function<void(Node *, std::vector<std::string> &)> &prepare = nullptr,
                                      const std::function<void(UndoAction &, Node *)> &extra = nullptr) {
    std::string node_name;
    const auto [root, parent] = creation_parent(parent_path, name, node_name);
    NewNode node(instantiate_node(type));
    node->set_name(to_godot(node_name));
    std::vector<std::string> applied = set_new_node_properties(node.get(), props);
    if (prepare)
        prepare(node.get(), applied);
    Node *n = node.get();
    attach_new_node(root, parent, node, {n}, "Create Node",
                    extra ? std::function<void(UndoAction &)>([&](UndoAction &a) { extra(a, n); }) : nullptr);
    return node_result(root, n, applied);
}

/// Changes node properties in one undo action (workflowSetProperties).
std::vector<std::string> set_node_properties(Node *root, Node *node, const Props &props,
                                             const std::string &action_name) {
    ensure_instance_edit_will_save(node, root);
    std::vector<Change> changes;
    std::vector<std::string> names = plan_node_changes(node, props, changes);
    if (!changes.empty()) {
        UndoAction action(action_name, root);
        add_changes(action, changes);
        action.commit();
        mark_unsaved();
    }
    return names;
}

// ---------------------------------------------------------------------------
// Resources

std::string load_path(const std::string &raw) { return res_path(raw); }

std::string save_path(const std::string &raw) {
    const std::string p = res_path(raw);
    ensure_inside_project(p);
    return p;
}

Ref<Resource> load_resource(const std::string &path, const String &type_hint = String()) {
    return ResourceLoader::get_singleton()->load(to_godot(path), type_hint, ResourceLoader::CACHE_MODE_REUSE);
}

/// instantiateResource.
Ref<Resource> instantiate_resource(const std::string &raw_type) {
    const std::string type = trim(raw_type);
    if (type.empty())
        fail("Resource type may not be empty");
    ClassDBSingleton *classdb = ClassDBSingleton::get_singleton();
    const StringName cls = to_godot(type);
    if (!classdb->class_exists(cls))
        fail("Unknown class: " + type);
    if (type != "Resource" && !classdb->is_parent_class(cls, "Resource"))
        fail("Class is not a Resource: " + type);
    if (!classdb->can_instantiate(cls))
        fail("Resource type is abstract or not instantiable: " + type);
    Ref<Resource> res = Object::cast_to<Resource>(classdb->instantiate(cls));
    if (res.is_null())
        fail("Could not instantiate resource type: " + type);
    return res;
}

/// expectedResourceTypes: the class name of an Object property, or its hint string.
std::vector<std::string> expected_types(const Dictionary &info) {
    const String class_name = info["class_name"];
    const String raw = class_name.is_empty() ? String(info["hint_string"]) : class_name;
    std::vector<std::string> out;
    const PackedStringArray parts = raw.split(",");
    for (int64_t i = 0; i < parts.size(); ++i) {
        const std::string t = trim(to_std(parts[i]));
        if (!t.empty())
            out.push_back(t);
    }
    return out;
}

/// True when the resource is one of the types, or its script extends a
/// script class with one of the names.
bool matches_any(const Ref<Resource> &res, const std::vector<std::string> &types) {
    ClassDBSingleton *classdb = ClassDBSingleton::get_singleton();
    for (const auto &t : types) {
        const StringName cls = to_godot(t);
        if (classdb->class_exists(cls)) {
            if (res->is_class(to_godot(t)))
                return true;
            continue;
        }
        for (Ref<Script> s = res->get_script(); s.is_valid(); s = s->get_base_script()) {
            if (to_std(String(s->get_global_name())) == t)
                return true;
        }
    }
    return false;
}

/// Loads a resource for an Object property, and checks its type.
Ref<Resource> resource_for_property(const Dictionary &info, const std::string &property, const std::string &path) {
    Ref<Resource> res = load_resource(path);
    if (res.is_null())
        fail("Could not load resource: " + path);
    const auto types = expected_types(info);
    if (!types.empty() && !matches_any(res, types))
        fail("Resource type '" + to_std(res->get_class()) + "' is incompatible with property '" + property + "'");
    return res;
}

/// resourceSet: sets, makes, or clears the Resource of a node property in one undo action.
proto::ResourceSetResult resource_set(const std::string &node_path, const std::string &raw_property,
                                      const std::optional<std::string> &resource_path, bool clear,
                                      const std::optional<std::string> &new_type) {
    Node *root = edited_scene_root();
    const std::string requested = trim(node_path);
    const std::string property = trim(raw_property);
    if (property.empty())
        fail("Property name may not be empty");
    if (int(resource_path.has_value()) + int(clear) + int(new_type.has_value()) != 1)
        fail("Provide exactly one of RESOURCE_PATH, --clear, or --new TYPE");
    Node *node = resolve_node(requested, root);
    if (node == nullptr)
        fail("Could not resolve node path: " + requested);
    ensure_instance_edit_will_save(node, root);
    const Dictionary info = property.rfind('_', 0) == 0 ? Dictionary() : find_property(node, property);
    if (info.is_empty())
        fail("Unknown property name '" + property + "'");
    if (int64_t(info["type"]) != Variant::OBJECT)
        fail("Property '" + property + "' does not accept a Resource");

    Ref<Resource> res;
    proto::ResourceSetResult r;
    if (new_type) {
        res = instantiate_resource(*new_type);
        const auto types = expected_types(info);
        if (!types.empty() && !matches_any(res, types))
            fail("Resource type '" + to_std(res->get_class()) + "' is incompatible with property '" + property + "'");
    } else if (resource_path) {
        const std::string path = load_path(*resource_path);
        res = resource_for_property(info, property, path);
        r.resource_path = path;
    }
    const StringName name = to_godot(property);
    UndoAction action("Set resource " + property, root);
    action->add_do_property(node, name, res.is_valid() ? Variant(res) : Variant());
    action->add_undo_property(node, name, node->get(name));
    action.commit();
    mark_unsaved();
    r.node_path = requested;
    r.property_name = property;
    if (res.is_valid())
        r.resource_type = to_std(res->get_class());
    return r;
}

/// applyResourceProperties: sets properties on a resource that is not saved yet.
std::vector<std::string> apply_resource_properties(const Props &props, Resource *res) {
    std::vector<std::string> changed;
    for (const auto &[raw_name, raw] : props) {
        const std::string name = trim(raw_name);
        if (name.empty())
            fail("Resource property name may not be empty");
        const Dictionary info = name[0] == '_' ? Dictionary() : find_property(res, name);
        if (info.is_empty())
            fail("Unknown resource property '" + name + "'");
        const bool is_object = int64_t(info["type"]) == Variant::OBJECT;
        const std::string value_text = trim(raw);
        Variant value;
        if (is_object && (value_text.rfind("res://", 0) == 0 || value_text.rfind("user://", 0) == 0)) {
            Ref<Resource> loaded = load_resource(value_text);
            if (loaded.is_null())
                fail("Could not load resource for '" + name + "': " + value_text);
            const auto types = expected_types(info);
            if (!types.empty() && !matches_any(loaded, types))
                fail("Resource type '" + to_std(loaded->get_class()) + "' is incompatible with property '" + name + "'");
            value = loaded;
        } else {
            value = parse_variant(raw, name);
        }
        if (is_object && value.get_type() != Variant::OBJECT && value.get_type() != Variant::NIL)
            fail("Property '" + name + "' needs a resource path, such as res://textures/albedo.png");
        res->set(to_godot(name), value);
        changed.push_back(name);
    }
    return changed;
}

/// Tells the editor about a new or changed file. EditorFileSystem::update_file
/// skips a file in a folder that the editor does not know yet, so a new folder
/// needs a scan.
void tell_editor(const std::string &path) { update_file(path); }

/// saveResource: saves to `path` (the resource takes the path) and tells the editor.
void save_resource(const Ref<Resource> &res, const std::string &path) {
    const String dir = to_godot(path).get_base_dir();
    if (!DirAccess::dir_exists_absolute(dir) && DirAccess::make_dir_recursive_absolute(dir) != OK)
        fail("Could not create folder: " + to_std(dir));
    const Error e = ResourceSaver::get_singleton()->save(res, to_godot(path), ResourceSaver::FLAG_CHANGE_PATH);
    if (e != OK)
        fail("Could not save resource " + path + ": " + to_std(UtilityFunctions::error_string(e)));
    tell_editor(path);
}

/// resourcePropertyValues: the editor-visible properties, sorted by name.
std::vector<proto::ResourceLoadProperty> resource_property_values(Object *object) {
    std::vector<Dictionary> list;
    std::set<std::string> seen;
    for (const Dictionary &info : property_infos(object)) {
        const std::string name = to_std(String(info["name"]));
        if (name.empty() || name[0] == '_' || !(int64_t(info["usage"]) & PROPERTY_USAGE_EDITOR) ||
            !seen.insert(name).second)
            continue;
        list.push_back(info);
    }
    std::stable_sort(list.begin(), list.end(), [](const Dictionary &a, const Dictionary &b) {
        return String(a["name"]).nocasecmp_to(String(b["name"])) < 0;
    });
    std::vector<proto::ResourceLoadProperty> out;
    for (const Dictionary &info : list) {
        const Variant v = object->get(String(info["name"]));
        out.push_back({to_std(String(info["name"])), user_visible_type(info),
                       v.get_type() == Variant::NIL ? "" : to_std(String(v))});
    }
    return out;
}

/// workflowProperties: the editor-visible properties in list order, values as text literals.
std::vector<proto::ResourceLoadProperty> workflow_properties(Object *object) {
    std::vector<proto::ResourceLoadProperty> out;
    std::set<std::string> seen;
    const int64_t skip = PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP;
    for (const Dictionary &info : property_infos(object)) {
        const std::string name = to_std(String(info["name"]));
        const int64_t usage = info["usage"];
        if (name.empty() || name[0] == '_' || !(usage & PROPERTY_USAGE_EDITOR) || (usage & skip) ||
            !seen.insert(name).second)
            continue;
        out.push_back({name, user_visible_type(info), game::variant_string(object->get(to_godot(name)))});
    }
    return out;
}

std::string resource_label(const Ref<Resource> &res) {
    const String p = res->get_path();
    return to_std(p.is_empty() ? res->get_class() : p);
}

// ---------------------------------------------------------------------------
// UI

Control::LayoutPreset anchor_preset(const std::string &raw) {
    static const std::map<std::string, Control::LayoutPreset> presets = {
        {"top_left", Control::PRESET_TOP_LEFT},       {"top_right", Control::PRESET_TOP_RIGHT},
        {"bottom_left", Control::PRESET_BOTTOM_LEFT}, {"bottom_right", Control::PRESET_BOTTOM_RIGHT},
        {"center_left", Control::PRESET_CENTER_LEFT}, {"center_top", Control::PRESET_CENTER_TOP},
        {"center_right", Control::PRESET_CENTER_RIGHT}, {"center_bottom", Control::PRESET_CENTER_BOTTOM},
        {"center", Control::PRESET_CENTER},           {"left_wide", Control::PRESET_LEFT_WIDE},
        {"top_wide", Control::PRESET_TOP_WIDE},       {"right_wide", Control::PRESET_RIGHT_WIDE},
        {"bottom_wide", Control::PRESET_BOTTOM_WIDE}, {"vcenter_wide", Control::PRESET_VCENTER_WIDE},
        {"hcenter_wide", Control::PRESET_HCENTER_WIDE}, {"full_rect", Control::PRESET_FULL_RECT},
        {"full", Control::PRESET_FULL_RECT}};
    const auto it = presets.find(key_of(raw));
    if (it == presets.end())
        fail("Unknown anchor preset '" + raw + "'");
    return it->second;
}

const char *const kAnchorProperties[] = {"anchor_left",  "anchor_top",  "anchor_right",  "anchor_bottom",
                                         "offset_left",  "offset_top",  "offset_right",  "offset_bottom"};

proto::UIAnchorResult ui_anchor(const proto::UIAnchorRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    Control *control = Object::cast_to<Control>(node);
    if (control == nullptr)
        fail("Node at " + req.node_path + " is not a Control");
    const Control::LayoutPreset preset = anchor_preset(req.preset);
    const std::string mode_name = key_of(req.resize_mode.value_or("minsize"));
    Control::LayoutPresetMode mode;
    if (mode_name == "minsize" || mode_name == "min_size")
        mode = Control::PRESET_MODE_MINSIZE;
    else if (mode_name == "keep_width")
        mode = Control::PRESET_MODE_KEEP_WIDTH;
    else if (mode_name == "keep_height")
        mode = Control::PRESET_MODE_KEEP_HEIGHT;
    else if (mode_name == "keep_size")
        mode = Control::PRESET_MODE_KEEP_SIZE;
    else
        fail("Unknown resize mode '" + req.resize_mode.value_or("") +
             "'; use minsize, keep_width, keep_height, keep_size");
    ensure_instance_edit_will_save(control, root);
    UndoAction action("Set Anchor Preset", root);
    action->add_do_method(control, "set_anchors_and_offsets_preset", int64_t(preset), int64_t(mode), req.margin);
    for (const char *p : kAnchorProperties)
        action->add_undo_property(control, p, control->get(p));
    action.commit();
    mark_unsaved();
    proto::UIAnchorResult r;
    r.node_path = editor_path(root, control);
    r.preset = req.preset;
    for (int i = 0; i < 4; ++i)
        r.anchors.push_back(control->get_anchor(Side(i)));
    r.offsets = {control->get_offset(SIDE_LEFT), control->get_offset(SIDE_TOP), control->get_offset(SIDE_RIGHT),
                 control->get_offset(SIDE_BOTTOM)};
    return r;
}

/// The property that holds the text of a node: text, or placeholder_text.
std::string text_property(Object *object) {
    if (has_property(object, "text"))
        return "text";
    if (has_property(object, "placeholder_text"))
        return "placeholder_text";
    return "";
}

proto::NodeSetPropertyResult ui_text(const proto::UITextRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    const std::string property = text_property(node);
    if (property.empty())
        fail(to_std(node->get_class()) + " has no text property");
    set_node_properties(root, node, {{property, string_literal(req.text)}}, "Update property " + property);
    return {trim(req.node_path), property, to_std(String(node->get(to_godot(property))))};
}

void ui_validate(const proto::UINodeSpec &spec, const std::string &path, std::vector<std::string> &warnings) {
    ClassDBSingleton *classdb = ClassDBSingleton::get_singleton();
    const StringName type = to_godot(spec.type);
    if (!classdb->class_exists(type) || !classdb->can_instantiate(type))
        fail(path + ": type '" + spec.type + "' cannot be instantiated");
    if (!classdb->is_parent_class(type, "Control"))
        fail(path + ": '" + spec.type + "' is not a Control");
    if (spec.anchor)
        anchor_preset(*spec.anchor);
    std::set<std::string> names;
    for (const auto &child : spec.children) {
        const std::string name = child.name.value_or(child.type);
        if (!names.insert(name).second)
            fail(path + ": duplicate child name '" + name + "'");
        ui_validate(child, path + "/" + name, warnings);
    }
    if (spec.text) {
        bool found = false;
        const TypedArray<Dictionary> list = classdb->class_get_property_list(type);
        for (int64_t i = 0; i < list.size() && !found; ++i) {
            const String n = Dictionary(list[i])["name"];
            found = n == String("text") || n == String("placeholder_text");
        }
        if (!found)
            warnings.push_back(path + ": '" + spec.type + "' has no text property; text ignored");
    }
}

/// Builds the nodes of a spec outside the scene. `nodes` gets every node in
/// pre-order; `anchors` the nodes that get an anchor preset.
Node *ui_build_tree(const proto::UINodeSpec &spec, std::vector<Node *> &nodes,
                    std::vector<std::pair<Control *, Control::LayoutPreset>> &anchors) {
    NewNode node(instantiate_node(spec.type));
    node->set_name(to_godot(spec.name.value_or(spec.type)));
    Props props(spec.props.begin(), spec.props.end());
    set_new_node_properties(node.get(), props);
    if (spec.text) {
        const std::string property = text_property(node.get());
        if (!property.empty())
            node->set(to_godot(property), to_godot(*spec.text));
    }
    if (spec.anchor)
        anchors.emplace_back(Object::cast_to<Control>(node.get()), anchor_preset(*spec.anchor));
    nodes.push_back(node.get());
    for (const auto &child : spec.children) {
        Node *c = ui_build_tree(child, nodes, anchors);
        node->add_child(c, true);
    }
    return node.release();
}

proto::UIBuildResult ui_build(const proto::UIBuildRequest &req) {
    const auto [root, parent] = workflow_node(req.parent_path);
    std::vector<std::string> warnings;
    const std::string root_name = req.spec.name.value_or(req.spec.type);
    if (parent->get_node_or_null(NodePath(to_godot(root_name))) != nullptr)
        fail(req.parent_path + " already has a child named '" + root_name + "'");
    ui_validate(req.spec, child_path(req.parent_path, root_name), warnings);
    proto::UIBuildResult r;
    r.warnings = warnings;
    if (req.dry_run) {
        r.dry_run = true;
        return r;
    }
    ensure_instance_edit_will_save(parent, root);
    std::vector<Node *> nodes;
    std::vector<std::pair<Control *, Control::LayoutPreset>> anchors;
    // When a value does not parse, ui_build_tree deletes the nodes that it
    // made, and the scene does not change.
    NewNode tree(ui_build_tree(req.spec, nodes, anchors));
    attach_new_node(root, parent, tree, nodes, "Build UI", [&](UndoAction &action) {
        for (const auto &[control, preset] : anchors)
            action->add_do_method(control, "set_anchors_and_offsets_preset", int64_t(preset),
                                  int64_t(Control::PRESET_MODE_MINSIZE), 0);
    });
    for (Node *n : nodes)
        r.created.push_back(editor_path(root, n));
    return r;
}

const char *const kDrawRecipeScriptPath = "res://xogot_draw_recipe.gd";

const char *const kDrawRecipeScript = R"GD(@tool
extends CanvasItem

## Declarative drawing attached by `xo ui draw`. Edit recipe_json to change the drawing.
@export_multiline var recipe_json: String = "":
	set(value):
		recipe_json = value
		_ops = null
		queue_redraw()

var _ops = null

func _color(v, fallback := Color.WHITE) -> Color:
	if v is String:
		return Color.html(v)
	if v is Array and v.size() >= 3:
		return Color(v[0], v[1], v[2], v[3] if v.size() > 3 else 1.0)
	return fallback

func _points(v) -> PackedVector2Array:
	var out := PackedVector2Array()
	for p in v:
		out.append(Vector2(p[0], p[1]))
	return out

func _draw() -> void:
	if _ops == null:
		var parsed = JSON.parse_string(recipe_json) if recipe_json != "" else []
		_ops = parsed if parsed is Array else []
	for op in _ops:
		if not op is Dictionary:
			continue
		var color := _color(op.get("color"))
		var width: float = op.get("width", -1.0)
		var filled: bool = op.get("filled", true)
		if op.has("line"):
			var pts := _points(op["line"])
			if pts.size() >= 2:
				draw_line(pts[0], pts[1], color, width, op.get("antialiased", false))
		elif op.has("rect"):
			var r = op["rect"]
			if r is Array and r.size() >= 4:
				draw_rect(Rect2(r[0], r[1], r[2], r[3]), color, filled, width)
		elif op.has("circle"):
			var c = op["circle"]
			if c is Array and c.size() >= 3:
				draw_circle(Vector2(c[0], c[1]), c[2], color, filled, width)
		elif op.has("arc"):
			var a = op["arc"]
			if a is Array and a.size() >= 5:
				draw_arc(Vector2(a[0], a[1]), a[2], deg_to_rad(a[3]), deg_to_rad(a[4]), op.get("points", 32), color, width if width > 0 else 1.0, op.get("antialiased", false))
		elif op.has("polyline"):
			draw_polyline(_points(op["polyline"]), color, width if width > 0 else 1.0, op.get("antialiased", false))
		elif op.has("polygon"):
			draw_colored_polygon(_points(op["polygon"]), color)
		elif op.has("string"):
			var s = op["string"]
			var at = s.get("at", [0, 16])
			draw_string(ThemeDB.fallback_font, Vector2(at[0], at[1]), str(s.get("text", "")), HORIZONTAL_ALIGNMENT_LEFT, -1, s.get("size", 16), color)
)GD";

/// validateDrawRecipe: refuses ops that the draw script cannot run.
void validate_draw_recipe(const json &ops) {
    auto flat = [](const json *value, std::size_t count, std::size_t index, const std::string &name,
                   const std::string &shape) {
        bool ok = value != nullptr && value->is_array() && value->size() >= count;
        for (std::size_t i = 0; ok && i < count; ++i)
            ok = (*value)[i].is_number();
        if (!ok)
            fail("draw op " + std::to_string(index) + " '" + name + "' needs " + shape);
    };
    auto point_list = [](const json *value, std::size_t minimum, std::size_t index, const std::string &name) {
        bool ok = value != nullptr && value->is_array() && value->size() >= minimum;
        if (ok) {
            for (const auto &p : *value)
                ok = ok && p.is_array() && p.size() >= 2 && p[0].is_number() && p[1].is_number();
        }
        if (!ok)
            fail("draw op " + std::to_string(index) + " '" + name + "' needs at least " + std::to_string(minimum) +
                 " points, each [x, y]");
    };
    static const std::vector<std::string> shapes = {"line", "rect", "circle", "arc", "polyline", "polygon", "string"};
    for (std::size_t index = 0; index < ops.size(); ++index) {
        const json &op = ops[index];
        const std::string i = std::to_string(index);
        if (!op.is_object())
            fail("draw op " + i + " must be an object");
        if (op.contains("color")) {
            const json &color = op["color"];
            if (color.is_string()) {
                // The draw script reads a string color with Color.html, which
                // takes only hex colors.
                (void)workflow_color(color.get<std::string>()); // checks the color
                if (!Color::html_is_valid(to_godot(color.get<std::string>())))
                    fail("draw op " + i + " 'color' string must be a hex color such as \"#ff8800\"; use [r, g, b, a] "
                         "for other colors");
            } else if (color.is_array()) {
                bool ok = color.size() == 3 || color.size() == 4;
                for (const auto &c : color)
                    ok = ok && c.is_number();
                if (!ok)
                    fail("draw op " + i + " 'color' array needs [r, g, b] or [r, g, b, a]");
            } else {
                fail("draw op " + i + " 'color' must be \"#ff8800\" or [r, g, b, a]");
            }
        }
        // The draw script gives these values to typed variables and to the
        // draw calls, so a wrong type fails at each redraw.
        auto check_type = [&](const json &object, const char *key, bool (json::*is_type)() const noexcept,
                              const char *kind) {
            if (object.contains(key) && !(object[key].*is_type)())
                fail("draw op " + i + " '" + key + "' must be " + kind);
        };
        check_type(op, "width", &json::is_number, "a number");
        check_type(op, "points", &json::is_number, "a number");
        check_type(op, "filled", &json::is_boolean, "true or false");
        check_type(op, "antialiased", &json::is_boolean, "true or false");
        std::vector<std::string> present;
        for (const auto &s : shapes) {
            if (op.contains(s))
                present.push_back(s);
        }
        if (present.size() != 1)
            fail("draw op " + i + " needs exactly one of line, rect, circle, arc, polyline, polygon, string");
        const std::string &shape = present[0];
        const json *value = &op[shape];
        if (shape == "rect")
            flat(value, 4, index, shape, "[x, y, width, height]");
        else if (shape == "circle")
            flat(value, 3, index, shape, "[x, y, radius]");
        else if (shape == "arc")
            flat(value, 5, index, shape, "[x, y, radius, startDegrees, endDegrees]");
        else if (shape == "line" || shape == "polyline")
            point_list(value, 2, index, shape);
        else if (shape == "polygon")
            point_list(value, 3, index, shape);
        else {
            if (!value->is_object() || !value->contains("text"))
                fail("draw op " + i + " 'string' needs {\"text\": ..., \"at\": [x, y]}");
            if (value->contains("at"))
                flat(&(*value)["at"], 2, index, "string.at", "[x, y]");
            check_type(*value, "size", &json::is_number, "a number");
        }
    }
}

proto::UIDrawResult ui_draw(const proto::UIDrawRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    if (!node->is_class("CanvasItem"))
        fail("Node at " + req.node_path + " is not a CanvasItem");
    const json ops = json::parse(req.recipe, nullptr, false);
    if (ops.is_discarded() || !ops.is_array())
        fail("The recipe must be a JSON array of drawing ops");
    validate_draw_recipe(ops);
    ensure_instance_edit_will_save(node, root);

    Ref<Script> current = node->get_script();
    if (current.is_valid() && to_std(current->get_path()) != kDrawRecipeScriptPath)
        fail(req.node_path + " already has script " + to_std(current->get_path()) +
             "; detach it first or draw on a child node");
    if (!FileAccess::file_exists(kDrawRecipeScriptPath)) {
        write_text_file(kDrawRecipeScriptPath, kDrawRecipeScript);
        tell_editor(kDrawRecipeScriptPath);
    }
    Ref<Script> script = current;
    if (script.is_null()) {
        script = ResourceLoader::get_singleton()->load(kDrawRecipeScriptPath, "Script");
        if (script.is_null())
            fail(std::string("Could not load script: ") + kDrawRecipeScriptPath);
    }
    UndoAction action("Draw Recipe", root);
    if (current.is_null())
        action->add_do_method(node, "set_script", script);
    action->add_do_property(node, "recipe_json", to_godot(req.recipe));
    if (current.is_null())
        action->add_undo_method(node, "set_script", Variant());
    else
        action->add_undo_property(node, "recipe_json", node->get("recipe_json"));
    action.commit();
    mark_unsaved();
    proto::UIDrawResult r;
    r.node_path = editor_path(root, node);
    r.script_path = kDrawRecipeScriptPath;
    r.ops = static_cast<std::int64_t>(ops.size());
    return r;
}

// ---------------------------------------------------------------------------
// Theme

std::pair<std::string, Ref<Theme>> load_theme(const std::string &raw) {
    const std::string path = save_path(raw);
    Ref<Theme> theme = load_resource(path, "Theme");
    if (theme.is_null())
        fail("Could not load Theme: " + path);
    return {path, theme};
}

int32_t clamp32(std::int64_t v) {
    return static_cast<int32_t>(std::clamp<std::int64_t>(v, INT32_MIN, INT32_MAX));
}

/// Theme::is_valid_type_name and is_valid_item_name: Godot ignores a change
/// with another name, so check the names before the change.
bool theme_identifier(const std::string &name) {
    return std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

void check_theme_type(const std::string &type) {
    if (!theme_identifier(type))
        fail("Invalid theme class name '" + type + "'; use letters, digits and '_'");
}

void check_theme_item(const std::string &item) {
    if (item.empty() || !theme_identifier(item))
        fail("Invalid theme item name '" + item + "'; use letters, digits and '_'");
}

/// Saves the theme. The theme is the cached one that the editor uses, so when
/// the save fails, `restore` puts back the old values before the error.
void save_theme(const Ref<Theme> &theme, const std::string &path, const std::function<void()> &restore) {
    try {
        save_resource(theme, path);
    } catch (...) {
        restore();
        throw;
    }
}

proto::UIOverrideResult ui_override(const proto::UIOverrideRequest &req) {
    Node *root = edited_scene_root();
    Node *node = require_node(req.node_path, root);
    ensure_instance_edit_will_save(node, root);
    auto *control = Object::cast_to<Control>(node);
    if (control == nullptr)
        fail("Node at " + req.node_path + " is not a Control");

    const std::size_t total = req.styleboxes.size() + req.fonts.size() + req.icons.size() + req.colors.size() +
                              req.constants.size() + req.font_sizes.size() + req.clear.size();
    if (total == 0)
        fail("Provide at least one override or --clear");

    // Pre-validate every override property name and value before mutating.
    std::vector<std::pair<std::string, Variant>> sets;
    auto check_prop = [&](const std::string &prop) {
        if (find_property(control, prop).is_empty())
            fail(to_std(control->get_class()) + " has no theme override '" + prop + "'");
    };
    for (const auto &[name, raw_path] : req.styleboxes) {
        check_theme_item(name);
        const std::string prop = "theme_override_styles/" + name;
        check_prop(prop);
        const std::string p = load_path(raw_path);
        Ref<Resource> res = load_resource(p);
        Ref<StyleBox> sb = res;
        if (sb.is_null())
            fail("Resource at " + p + " is not a StyleBox");
        sets.emplace_back(prop, Variant(sb));
    }
    for (const auto &[name, raw_path] : req.fonts) {
        check_theme_item(name);
        const std::string prop = "theme_override_fonts/" + name;
        check_prop(prop);
        const std::string p = load_path(raw_path);
        Ref<Resource> res = load_resource(p);
        Ref<Font> font = res;
        if (font.is_null())
            fail("Resource at " + p + " is not a Font");
        sets.emplace_back(prop, Variant(font));
    }
    for (const auto &[name, raw_path] : req.icons) {
        check_theme_item(name);
        const std::string prop = "theme_override_icons/" + name;
        check_prop(prop);
        const std::string p = load_path(raw_path);
        Ref<Resource> res = load_resource(p);
        Ref<Texture2D> tex = res;
        if (tex.is_null())
            fail("Resource at " + p + " is not a Texture2D");
        sets.emplace_back(prop, Variant(tex));
    }
    for (const auto &[name, color_text] : req.colors) {
        check_theme_item(name);
        const std::string prop = "theme_override_colors/" + name;
        check_prop(prop);
        sets.emplace_back(prop, Variant(workflow_color(color_text)));
    }
    for (const auto &[name, val] : req.constants) {
        check_theme_item(name);
        const std::string prop = "theme_override_constants/" + name;
        check_prop(prop);
        sets.emplace_back(prop, Variant(static_cast<std::int64_t>(clamp32(val))));
    }
    for (const auto &[name, val] : req.font_sizes) {
        check_theme_item(name);
        const std::string prop = "theme_override_font_sizes/" + name;
        check_prop(prop);
        sets.emplace_back(prop, Variant(static_cast<std::int64_t>(clamp32(val))));
    }
    static const std::set<std::string> kGroups = {"styles", "fonts", "icons", "colors", "constants", "font_sizes"};
    for (const auto &raw : req.clear) {
        const std::string entry = trim(raw);
        const auto slash = entry.find('/');
        if (slash == std::string::npos)
            fail("--clear takes GROUP/NAME, such as styles/normal");
        const std::string group = entry.substr(0, slash);
        const std::string item = entry.substr(slash + 1);
        if (!kGroups.count(group) || item.empty())
            fail("--clear takes GROUP/NAME (styles, fonts, icons, colors, constants, font_sizes), got '" + entry + "'");
        check_theme_item(item);
        const std::string prop = "theme_override_" + group + "/" + item;
        check_prop(prop);
        sets.emplace_back(prop, Variant());
    }

    std::vector<std::string> changed;
    UndoAction action("Set UI Theme Overrides", root);
    for (const auto &[prop, val] : sets) {
        const StringName sn(to_godot(prop));
        const Variant prev = control->get(sn);
        action->add_do_property(control, sn, val);
        action->add_undo_property(control, sn, prev);
        changed.push_back(prop);
    }
    action.commit();
    mark_unsaved();
    std::sort(changed.begin(), changed.end());
    proto::UIOverrideResult out;
    out.node_path = editor_path(root, control);
    out.changed_properties = std::move(changed);
    return out;
}

proto::ResourceMutationResult theme_set(const proto::ThemeSetRequest &req) {
    auto [path, theme] = load_theme(req.path);
    check_theme_type(req.theme_type);
    const StringName type = to_godot(req.theme_type);
    // Check every name and parse/load every value first, so a bad value changes nothing.
    std::vector<std::pair<std::string, Color>> colors;
    for (const auto &[name, text] : req.colors) {
        check_theme_item(name);
        colors.emplace_back(name, workflow_color(text));
    }
    for (const auto &entry : req.constants)
        check_theme_item(entry.first);
    for (const auto &entry : req.font_sizes)
        check_theme_item(entry.first);
    std::vector<std::pair<std::string, Ref<Font>>> fonts;
    if (req.fonts) {
        for (const auto &[name, raw_path] : *req.fonts) {
            check_theme_item(name);
            const std::string p = load_path(raw_path);
            Ref<Font> font = load_resource(p);
            if (font.is_null())
                fail("Resource at " + p + " is not a Font");
            fonts.emplace_back(name, font);
        }
    }
    std::vector<std::pair<std::string, Ref<Texture2D>>> icons;
    if (req.icons) {
        for (const auto &[name, raw_path] : *req.icons) {
            check_theme_item(name);
            const std::string p = load_path(raw_path);
            Ref<Texture2D> icon = load_resource(p);
            if (icon.is_null())
                fail("Resource at " + p + " is not a Texture2D");
            icons.emplace_back(name, icon);
        }
    }
    const Ref<Theme> old = theme->duplicate();
    std::vector<std::string> changed;
    for (const auto &[name, color] : colors) {
        theme->set_color(to_godot(name), type, color);
        changed.push_back("color/" + name);
    }
    for (const auto &[name, value] : req.constants) {
        theme->set_constant(to_godot(name), type, clamp32(value));
        changed.push_back("constant/" + name);
    }
    for (const auto &[name, value] : req.font_sizes) {
        theme->set_font_size(to_godot(name), type, clamp32(value));
        changed.push_back("font_size/" + name);
    }
    for (const auto &[name, font] : fonts) {
        theme->set_font(to_godot(name), type, font);
        changed.push_back("font/" + name);
    }
    for (const auto &[name, icon] : icons) {
        theme->set_icon(to_godot(name), type, icon);
        changed.push_back("icon/" + name);
    }
    save_theme(theme, path, [&, theme = theme]() {
        for (const auto &entry : colors) {
            const StringName item = to_godot(entry.first);
            if (old->has_color(item, type))
                theme->set_color(item, type, old->get_color(item, type));
            else
                theme->clear_color(item, type);
        }
        for (const auto &entry : req.constants) {
            const StringName item = to_godot(entry.first);
            if (old->has_constant(item, type))
                theme->set_constant(item, type, old->get_constant(item, type));
            else
                theme->clear_constant(item, type);
        }
        for (const auto &entry : req.font_sizes) {
            const StringName item = to_godot(entry.first);
            if (old->has_font_size(item, type))
                theme->set_font_size(item, type, old->get_font_size(item, type));
            else
                theme->clear_font_size(item, type);
        }
        for (const auto &entry : fonts) {
            const StringName item = to_godot(entry.first);
            if (old->has_font(item, type))
                theme->set_font(item, type, old->get_font(item, type));
            else
                theme->clear_font(item, type);
        }
        for (const auto &entry : icons) {
            const StringName item = to_godot(entry.first);
            if (old->has_icon(item, type))
                theme->set_icon(item, type, old->get_icon(item, type));
            else
                theme->clear_icon(item, type);
        }
    });
    std::sort(changed.begin(), changed.end());
    return {path, std::string("Theme"), changed};
}

proto::ResourceMutationResult theme_style_box(const proto::ThemeStyleBoxRequest &req) {
    auto [path, theme] = load_theme(req.path);
    check_theme_type(req.theme_type);
    check_theme_item(req.item);
    const StringName item = to_godot(req.item), type = to_godot(req.theme_type);
    const bool has_texture_opts = req.texture.has_value() || req.texture_margins.has_value() ||
                                  req.axis_stretch.has_value() || req.draw_center.has_value() ||
                                  req.modulate_color.has_value();
    const std::string box_type =
        req.box_type ? lower(trim(*req.box_type)) : (has_texture_opts ? std::string("texture") : std::string("flat"));
    if (box_type != "flat" && box_type != "texture")
        fail("Unknown stylebox --type '" + box_type + "'; use flat or texture");
    if (box_type == "flat" && has_texture_opts)
        fail("Texture stylebox options (--texture, --texture-margins, --axis-stretch, --draw-center, --modulate) "
             "cannot be used with --type flat; use --type texture");

    const Ref<StyleBox> old = theme->has_stylebox(item, type) ? theme->get_stylebox(item, type) : Ref<StyleBox>();
    Ref<StyleBox> result_box;
    std::vector<std::string> changed;

    auto apply_content_margins = [&](StyleBox *sb) {
        if (!req.content_margins)
            return;
        const auto &m = *req.content_margins;
        if (m.size() != 1 && m.size() != 4)
            fail("content_margins takes one value or left,top,right,bottom");
        if (m.size() == 1) {
            sb->set_content_margin_all(static_cast<float>(m[0]));
        } else {
            sb->set_content_margin(SIDE_LEFT, static_cast<float>(m[0]));
            sb->set_content_margin(SIDE_TOP, static_cast<float>(m[1]));
            sb->set_content_margin(SIDE_RIGHT, static_cast<float>(m[2]));
            sb->set_content_margin(SIDE_BOTTOM, static_cast<float>(m[3]));
        }
        changed.push_back("content_margins");
    };

    if (box_type == "texture") {
        Ref<StyleBoxTexture> existing = old;
        Ref<StyleBoxTexture> box;
        if (existing.is_valid())
            box = existing->duplicate();
        if (box.is_null())
            box.instantiate();
        if (req.texture) {
            const std::string tp = load_path(*req.texture);
            Ref<Texture2D> tex = load_resource(tp);
            if (tex.is_null())
                fail("Resource at " + tp + " is not a Texture2D");
            box->set_texture(tex);
            changed.push_back("texture");
        }
        if (req.texture_margins) {
            const auto &m = *req.texture_margins;
            if (m.size() != 1 && m.size() != 4)
                fail("texture_margins takes one value or left,top,right,bottom");
            if (m.size() == 1) {
                box->set_texture_margin_all(static_cast<float>(m[0]));
            } else {
                box->set_texture_margin(SIDE_LEFT, static_cast<float>(m[0]));
                box->set_texture_margin(SIDE_TOP, static_cast<float>(m[1]));
                box->set_texture_margin(SIDE_RIGHT, static_cast<float>(m[2]));
                box->set_texture_margin(SIDE_BOTTOM, static_cast<float>(m[3]));
            }
            changed.push_back("texture_margins");
        }
        if (req.axis_stretch) {
            const std::string mode = lower(trim(*req.axis_stretch));
            StyleBoxTexture::AxisStretchMode m = StyleBoxTexture::AXIS_STRETCH_MODE_STRETCH;
            if (mode == "stretch")
                m = StyleBoxTexture::AXIS_STRETCH_MODE_STRETCH;
            else if (mode == "tile")
                m = StyleBoxTexture::AXIS_STRETCH_MODE_TILE;
            else if (mode == "tile_fit" || mode == "tile-fit")
                m = StyleBoxTexture::AXIS_STRETCH_MODE_TILE_FIT;
            else
                fail("Unknown --axis-stretch '" + *req.axis_stretch + "'; use stretch, tile, or tile_fit");
            box->set_h_axis_stretch_mode(m);
            box->set_v_axis_stretch_mode(m);
            changed.push_back("axis_stretch");
        }
        if (req.draw_center) {
            box->set_draw_center(*req.draw_center);
            changed.push_back("draw_center");
        }
        if (req.modulate_color) {
            box->set_modulate(workflow_color(*req.modulate_color));
            changed.push_back("modulate_color");
        }
        apply_content_margins(box.ptr());
        result_box = box;
    } else {
        Ref<StyleBoxFlat> existing = old;
        Ref<StyleBoxFlat> box;
        if (existing.is_valid())
            box = existing->duplicate();
        if (box.is_null())
            box.instantiate();
        if (req.bg_color) {
            box->set_bg_color(workflow_color(*req.bg_color));
            changed.push_back("bg_color");
        }
        if (req.border_width) {
            box->set_border_width_all(clamp32(*req.border_width));
            changed.push_back("border_width");
        }
        if (req.border_color) {
            box->set_border_color(workflow_color(*req.border_color));
            changed.push_back("border_color");
        }
        if (req.corner_radius) {
            box->set_corner_radius_all(clamp32(*req.corner_radius));
            changed.push_back("corner_radius");
        }
        apply_content_margins(box.ptr());
        if (req.shadow_size) {
            box->set_shadow_size(clamp32(*req.shadow_size));
            changed.push_back("shadow_size");
        }
        if (req.shadow_color) {
            box->set_shadow_color(workflow_color(*req.shadow_color));
            changed.push_back("shadow_color");
        }
        if (req.antialias) {
            box->set_anti_aliased(*req.antialias);
            changed.push_back("anti_aliasing");
        }
        result_box = box;
    }
    theme->set_stylebox(item, type, result_box);
    save_theme(theme, path, [&, theme = theme]() {
        if (old.is_valid())
            theme->set_stylebox(item, type, old);
        else
            theme->clear_stylebox(item, type);
    });
    changed.insert(changed.begin(), "stylebox/" + req.theme_type + "/" + req.item);
    return {path, std::string("Theme"), changed};
}

// ---------------------------------------------------------------------------
// Material

const std::map<std::string, Props> &material_presets() {
    static const std::map<std::string, Props> presets = {
        {"metal", {{"metallic", "1.0"}, {"roughness", "0.3"}, {"metallic_specular", "0.6"}}},
        {"glass",
         {{"transparency", "1"}, {"albedo_color", "Color(0.9, 0.95, 1, 0.25)"}, {"roughness", "0.05"},
          {"metallic", "0.1"}}},
        {"emissive",
         {{"emission_enabled", "true"}, {"emission", "Color(1, 0.8, 0.4, 1)"}, {"emission_energy_multiplier", "2.0"}}},
        {"unlit", {{"shading_mode", "0"}}},
        {"matte", {{"roughness", "1.0"}, {"metallic", "0.0"}}},
        {"ceramic",
         {{"roughness", "0.12"}, {"metallic", "0.0"}, {"metallic_specular", "0.7"}, {"clearcoat_enabled", "true"},
          {"clearcoat", "0.5"}}},
    };
    return presets;
}

proto::ResourceMutationResult material_create(const proto::MaterialCreateRequest &req) {
    const std::string path = save_path(req.path);
    if (FileAccess::file_exists(to_godot(path)))
        fail("Resource already exists: " + path);
    const std::string kind = lower(req.kind);
    std::string type_name;
    if (kind == "standard" || kind == "standard3d")
        type_name = "StandardMaterial3D";
    else if (kind == "orm")
        type_name = "ORMMaterial3D";
    else if (kind == "canvas" || kind == "canvasitem" || kind == "2d")
        type_name = "CanvasItemMaterial";
    else if (kind == "shader")
        type_name = "ShaderMaterial";
    else
        fail("Unknown material kind '" + req.kind + "'; use standard, orm, canvas, or shader");
    Ref<Resource> material = instantiate_resource(type_name);
    std::vector<std::string> changed;
    const std::string preset = lower(req.preset.value_or(""));
    if (!preset.empty()) {
        const auto it = material_presets().find(preset);
        if (it == material_presets().end())
            fail("Unknown material preset '" + preset + "'; use metal, glass, emissive, unlit, matte, or ceramic");
        if (!material->is_class("BaseMaterial3D"))
            fail("Presets apply to standard and orm materials");
        const auto names = apply_resource_properties(it->second, material.ptr());
        changed.insert(changed.end(), names.begin(), names.end());
    }
    ShaderMaterial *shader_material = Object::cast_to<ShaderMaterial>(material.ptr());
    const std::string shader_path = trim(req.shader_path.value_or(""));
    if (shader_material == nullptr && !shader_path.empty())
        fail("--shader applies to shader materials only");
    if (shader_material != nullptr) {
        if (!shader_path.empty()) {
            Ref<Shader> shader = load_resource(load_path(shader_path), "Shader");
            if (shader.is_null())
                fail("Could not load shader: " + shader_path);
            shader_material->set_shader(shader);
            changed.push_back("shader");
        }
        for (const auto &[name, raw] : req.uniforms) {
            shader_material->set_shader_parameter(to_godot(name), parse_variant(raw, name));
            changed.push_back("shader_parameter/" + name);
        }
    } else if (!req.uniforms.empty()) {
        fail("Uniforms apply to shader materials only");
    }
    Props props(req.properties.begin(), req.properties.end());
    const auto names = apply_resource_properties(props, material.ptr());
    changed.insert(changed.end(), names.begin(), names.end());
    save_resource(material, path);
    return {path, to_std(material->get_class()), changed};
}

proto::MaterialInfoResult material_info(const proto::ResourceLoadRequest &req) {
    const std::string path = load_path(req.path);
    Ref<Material> material = load_resource(path, "Material");
    if (material.is_null())
        fail("Could not load material: " + path);
    proto::MaterialInfoResult r;
    r.path = path;
    r.type = to_std(material->get_class());
    r.properties = resource_property_values(material.ptr());
    if (ShaderMaterial *sm = Object::cast_to<ShaderMaterial>(material.ptr())) {
        Ref<Shader> shader = sm->get_shader();
        if (shader.is_valid()) {
            if (!shader->get_path().is_empty())
                r.shader_path = to_std(shader->get_path());
            const Array list = shader->get_shader_uniform_list();
            for (int64_t i = 0; i < list.size(); ++i) {
                const Dictionary entry = list[i];
                if (!entry.has("name"))
                    continue;
                const String name = entry["name"];
                const std::string type =
                    entry.has("type") ? to_std(Variant::get_type_name(Variant::Type(int64_t(entry["type"])))) : "Variant";
                r.uniforms.push_back({to_std(name), type, game::variant_string(sm->get_shader_parameter(name))});
            }
        }
    }
    return r;
}

proto::ResourceSetResult material_assign(const proto::MaterialAssignRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    const std::string slot = lower(req.slot);
    std::string property;
    if (slot == "override") {
        if (!node->is_class("GeometryInstance3D"))
            fail("The override slot needs a GeometryInstance3D (MeshInstance3D, CSG, ...)");
        property = "material_override";
    } else if (slot == "canvas") {
        if (!node->is_class("CanvasItem"))
            fail("The canvas slot needs a CanvasItem");
        property = "material";
    } else if (slot == "particles") {
        property = "process_material";
    } else if (slot.rfind("surface:", 0) == 0 && slot.size() > 8 &&
               slot.find_first_not_of("0123456789", 8) == std::string::npos) {
        if (!node->is_class("MeshInstance3D"))
            fail("Surface slots need a MeshInstance3D");
        property = "surface_material_override/" + std::to_string(std::stoll(slot.substr(8)));
    } else {
        fail("Unknown slot '" + req.slot + "'; use override, surface:N, canvas, or particles");
    }
    return resource_set(req.node_path, property, req.clear ? std::nullopt : req.material_path, req.clear,
                        std::nullopt);
}

// ---------------------------------------------------------------------------
// Particles

struct ParticlePreset {
    double direction[3] = {0, -1, 0};
    double spread = 45;
    double velocity[2] = {20, 40};
    double gravity[3] = {0, 98, 0};
    const char *color = "Color(1, 1, 1, 1)";
    double scale[2] = {1, 1};
    int amount = 32;
    double lifetime = 1.0;
    double explosiveness = 0.0;
    bool one_shot = false;
    std::optional<double> turbulence;
};

const std::map<std::string, ParticlePreset> &particle_presets() {
    auto make = [](std::initializer_list<double> dir, double spread, std::initializer_list<double> vel,
                   std::initializer_list<double> grav, const char *color, std::initializer_list<double> scale,
                   int amount, double lifetime, double explosiveness = 0, bool one_shot = false,
                   std::optional<double> turbulence = std::nullopt) {
        ParticlePreset p;
        std::copy(dir.begin(), dir.end(), p.direction);
        p.spread = spread;
        std::copy(vel.begin(), vel.end(), p.velocity);
        std::copy(grav.begin(), grav.end(), p.gravity);
        p.color = color;
        std::copy(scale.begin(), scale.end(), p.scale);
        p.amount = amount;
        p.lifetime = lifetime;
        p.explosiveness = explosiveness;
        p.one_shot = one_shot;
        p.turbulence = turbulence;
        return p;
    };
    static const std::map<std::string, ParticlePreset> presets = {
        {"fire", make({0, -1, 0}, 15, {30, 60}, {0, -40, 0}, "Color(1, 0.55, 0.1, 1)", {2, 4}, 48, 1.2)},
        {"smoke", make({0, -1, 0}, 20, {10, 25}, {0, -10, 0}, "Color(0.6, 0.6, 0.6, 0.5)", {4, 8}, 24, 3, 0, false,
                       0.3)},
        {"spark", make({0, -1, 0}, 60, {120, 220}, {0, 300, 0}, "Color(1, 0.9, 0.4, 1)", {1, 2}, 40, 0.6, 0.9, true)},
        {"magic", make({0, -1, 0}, 180, {5, 20}, {0, -20, 0}, "Color(0.6, 0.4, 1, 1)", {1.5, 3}, 48, 2, 0, false,
                       0.5)},
        {"rain", make({0, 1, 0}, 3, {400, 500}, {0, 200, 0}, "Color(0.7, 0.8, 1, 0.6)", {1, 1.5}, 300, 1.5)},
        {"explosion",
         make({0, -1, 0}, 180, {150, 300}, {0, 60, 0}, "Color(1, 0.6, 0.2, 1)", {3, 6}, 64, 0.8, 1, true)},
        {"lightning",
         make({0, 1, 0}, 10, {600, 900}, {0, 0, 0}, "Color(0.8, 0.9, 1, 1)", {1, 2}, 12, 0.15, 1, true)},
    };
    return presets;
}

/// Presets are in 2D screen space (Y down); 3D world space is Y up.
std::string particle_vector(const double v[3], bool is_2d, bool cpu, double scale) {
    const double y = is_2d ? v[1] : -v[1];
    if (cpu && is_2d)
        return vec2(v[0] * scale, y * scale);
    return vec3(v[0] * scale, y * scale, v[2] * scale);
}

std::pair<Props, Props> particle_preset_properties(const ParticlePreset &p, bool is_2d, bool cpu) {
    const double magnitude = is_2d ? 1.0 : 0.01;
    Props node = {{"amount", std::to_string(p.amount)},
                  {"lifetime", num(p.lifetime)},
                  {"explosiveness", num(p.explosiveness)},
                  {"one_shot", p.one_shot ? "true" : "false"}};
    Props process = {{"direction", particle_vector(p.direction, is_2d, cpu, 1)},
                     {"spread", num(p.spread)},
                     {"initial_velocity_min", num(p.velocity[0] * magnitude)},
                     {"initial_velocity_max", num(p.velocity[1] * magnitude)},
                     {"gravity", particle_vector(p.gravity, is_2d, cpu, magnitude)},
                     {"color", p.color}};
    const double scale = is_2d ? 1 : 0.25;
    if (cpu) {
        process["scale_amount_min"] = num(p.scale[0] * scale);
        process["scale_amount_max"] = num(p.scale[1] * scale);
        for (const auto &[k, v] : process)
            node[k] = v;
        return {node, {}};
    }
    process["scale_min"] = num(p.scale[0] * scale);
    process["scale_max"] = num(p.scale[1] * scale);
    if (p.turbulence) {
        process["turbulence_enabled"] = "true";
        process["turbulence_noise_strength"] = num(*p.turbulence);
    }
    return {node, process};
}

Ref<Material> process_material(Node *node) { return node->get("process_material"); }

bool dimension_2d(const std::string &raw) {
    const std::string d = lower(raw);
    if (d == "2d")
        return true;
    if (d == "3d")
        return false;
    fail("dimension must be 2d or 3d");
}

proto::WorkflowNodeResult particles_create(const proto::ParticlesCreateRequest &req) {
    const bool is_2d = dimension_2d(req.dimension);
    const std::string type = std::string(req.cpu ? "CPUParticles" : "GPUParticles") + (is_2d ? "2D" : "3D");
    Props node_props, process_props;
    const std::string preset = lower(req.preset.value_or(""));
    if (!preset.empty()) {
        const auto it = particle_presets().find(preset);
        if (it == particle_presets().end())
            fail("Unknown particle preset '" + preset +
                 "'; use fire, smoke, spark, magic, rain, explosion, or lightning");
        std::tie(node_props, process_props) = particle_preset_properties(it->second, is_2d, req.cpu);
    }
    if (req.amount)
        node_props["amount"] = std::to_string(*req.amount);
    if (req.lifetime)
        node_props["lifetime"] = num(*req.lifetime);
    if (req.one_shot)
        node_props["one_shot"] = "true";
    for (const auto &[k, v] : req.properties)
        node_props[k] = v;
    return create_node(req.parent_path, req.name, type, node_props,
                       [&](Node *node, std::vector<std::string> &applied) {
                           if (req.cpu)
                               return;
                           Ref<Resource> material = instantiate_resource("ParticleProcessMaterial");
                           for (const auto &[name, raw] : process_props) {
                               material->set(to_godot(name), object_value(material.ptr(), name, raw));
                               applied.push_back("process_material:" + name);
                           }
                           node->set("process_material", material);
                       });
}

proto::WorkflowNodeResult particles_configure(const proto::ParticlesConfigureRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    ensure_instance_edit_will_save(node, root);
    std::vector<Change> changes;
    Props node_props(req.node_properties.begin(), req.node_properties.end());
    Props process_props(req.process_properties.begin(), req.process_properties.end());
    std::vector<std::string> applied = plan_node_changes(node, node_props, changes);
    std::vector<std::string> warnings;
    if (!process_props.empty()) {
        const String cls = node->get_class();
        if (cls.begins_with("GPUParticles")) {
            Ref<Material> material = process_material(node);
            if (material.is_null())
                fail(req.node_path + " has no process material; create one with `xo resource inline " + req.node_path +
                     " process_material --type ParticleProcessMaterial`");
            for (const auto &[name, raw] : process_props) {
                changes.push_back({material.ptr(), name, object_value(material.ptr(), name, raw),
                                   material->get(to_godot(name))});
                applied.push_back("process_material:" + name);
            }
        } else if (cls.begins_with("CPUParticles")) {
            const auto names = plan_node_changes(node, process_props, changes);
            applied.insert(applied.end(), names.begin(), names.end());
        } else {
            warnings.push_back(to_std(cls) + " is not a particle emitter");
        }
    }
    if (!changes.empty()) {
        UndoAction action("Configure Particles", root);
        add_changes(action, changes);
        action.commit();
        mark_unsaved();
    }
    return node_result(root, node, applied, warnings);
}

proto::ResourceSetResult particles_draw_pass(const proto::ParticlesDrawPassRequest &req) {
    if (req.index < 1 || req.index > 4)
        fail("Draw pass index must be 1-4");
    return resource_set(req.node_path, "draw_pass_" + std::to_string(req.index), req.mesh_path,
                        !req.mesh_path.has_value(), std::nullopt);
}

proto::WorkflowNodeResult particles_restart(const proto::AnimatedSpriteNodeRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    if (!node->has_method("restart"))
        fail(to_std(node->get_class()) + " is not a particle emitter");
    node->call("restart");
    return node_result(root, node);
}

proto::ParticlesInfoResult particles_info(const proto::AnimatedSpriteNodeRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    proto::ParticlesInfoResult r;
    r.node_path = editor_path(root, node);
    r.type = to_std(node->get_class());
    r.properties = workflow_properties(node);
    Ref<Material> material = process_material(node);
    if (material.is_valid()) {
        r.process_material = resource_label(material);
        r.process_properties = workflow_properties(material.ptr());
    }
    for (int i = 1; i <= 4; ++i) {
        Ref<Mesh> mesh = node->get(to_godot("draw_pass_" + std::to_string(i)));
        if (mesh.is_valid())
            r.draw_passes.push_back(resource_label(mesh));
    }
    return r;
}

// ---------------------------------------------------------------------------
// Camera

const Props &camera_preset(bool is_2d, const std::string &name) {
    static const std::map<std::string, Props> presets_2d = {
        {"top-down", {{"position_smoothing_enabled", "true"}, {"position_smoothing_speed", "8.0"}}},
        {"platformer",
         {{"position_smoothing_enabled", "true"},
          {"position_smoothing_speed", "5.0"},
          {"drag_horizontal_enabled", "true"},
          {"drag_vertical_enabled", "true"},
          {"drag_left_margin", "0.2"},
          {"drag_right_margin", "0.2"},
          {"drag_top_margin", "0.3"},
          {"drag_bottom_margin", "0.3"}}},
        {"cinematic",
         {{"position_smoothing_enabled", "true"},
          {"position_smoothing_speed", "2.0"},
          {"rotation_smoothing_enabled", "true"}}},
        {"action", {{"position_smoothing_enabled", "true"}, {"position_smoothing_speed", "12.0"}}},
    };
    static const std::map<std::string, Props> presets_3d = {
        {"top-down", {{"fov", "50.0"}, {"rotation_degrees", "Vector3(-60, 0, 0)"}, {"position", "Vector3(0, 12, 7)"}}},
        {"platformer", {{"fov", "60.0"}, {"position", "Vector3(0, 3, 10)"}}},
        {"cinematic", {{"fov", "35.0"}, {"near", "0.1"}, {"far", "500.0"}}},
        {"action", {{"fov", "75.0"}, {"near", "0.05"}, {"far", "1000.0"}}},
    };
    const auto &presets = is_2d ? presets_2d : presets_3d;
    const auto it = presets.find(name);
    if (it == presets.end())
        fail("Unknown camera preset '" + name + "'; use top-down, platformer, cinematic, or action");
    return it->second;
}

proto::WorkflowNodeResult camera_create(const proto::CameraCreateRequest &req) {
    const bool is_2d = dimension_2d(req.dimension);
    Props props;
    const std::string preset = lower(req.preset.value_or(""));
    if (!preset.empty())
        props = camera_preset(is_2d, preset);
    for (const auto &[k, v] : req.properties)
        props[k] = v;
    if (req.make_current)
        props[is_2d ? "enabled" : "current"] = "true";
    return create_node(req.parent_path, req.name, is_2d ? "Camera2D" : "Camera3D", props, nullptr,
                       [&](UndoAction &action, Node *node) {
                           if (req.make_current && is_2d)
                               action->add_do_method(node, "make_current");
                       });
}

proto::WorkflowNodeResult camera_set(const proto::CameraSetRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    Props props(req.properties.begin(), req.properties.end());
    if (Object::cast_to<Camera2D>(node) != nullptr) {
        if (req.limits) {
            if (req.limits->size() != 4)
                fail("limits takes left,top,right,bottom");
            const char *names[] = {"limit_left", "limit_top", "limit_right", "limit_bottom"};
            for (int i = 0; i < 4; ++i) {
                const double v = (*req.limits)[i];
                if (!std::isfinite(v))
                    fail("Camera limits must be finite");
                props[names[i]] = std::to_string(static_cast<std::int64_t>(std::clamp(v, -1e9, 1e9)));
            }
        }
        if (req.smoothing) {
            props["position_smoothing_enabled"] = *req.smoothing > 0 ? "true" : "false";
            if (*req.smoothing > 0)
                props["position_smoothing_speed"] = num(*req.smoothing);
        }
        if (req.drag_horizontal) {
            if (req.drag_horizontal->size() != 2)
                fail("drag_horizontal takes left,right margins");
            props["drag_horizontal_enabled"] = "true";
            props["drag_left_margin"] = num((*req.drag_horizontal)[0]);
            props["drag_right_margin"] = num((*req.drag_horizontal)[1]);
        }
        if (req.drag_vertical) {
            if (req.drag_vertical->size() != 2)
                fail("drag_vertical takes top,bottom margins");
            props["drag_vertical_enabled"] = "true";
            props["drag_top_margin"] = num((*req.drag_vertical)[0]);
            props["drag_bottom_margin"] = num((*req.drag_vertical)[1]);
        }
    } else if (Object::cast_to<Camera3D>(node) != nullptr) {
        if (req.fov)
            props["fov"] = num(*req.fov);
        if (req.near)
            props["near"] = num(*req.near);
        if (req.far)
            props["far"] = num(*req.far);
        if (req.projection) {
            const std::string p = lower(*req.projection);
            if (p == "perspective")
                props["projection"] = "0";
            else if (p == "orthogonal" || p == "ortho")
                props["projection"] = "1";
            else if (p == "frustum")
                props["projection"] = "2";
            else
                fail("Unknown projection '" + p + "'");
        }
    } else {
        fail("Node at " + req.node_path + " is not a camera");
    }
    const auto applied = set_node_properties(root, node, props, "Configure Camera");
    return node_result(root, node, applied);
}

proto::WorkflowNodeResult camera_follow(const proto::CameraFollowRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    const bool is_2d = Object::cast_to<Camera2D>(node) != nullptr;
    if (!is_2d && Object::cast_to<Camera3D>(node) == nullptr)
        fail("Node at " + req.node_path + " is not a camera");
    // The checks of `node move`.
    ensure_instance_edit_will_save(node, root);
    if (node == root)
        fail("Cannot move the scene root node");
    Node *current_parent = node->get_parent();
    if (current_parent == nullptr)
        fail("Node has no parent: " + req.node_path);
    const std::string target_path = trim(req.target_path);
    Node *target = resolve_node(target_path, root);
    if (target == nullptr)
        fail("Could not resolve target parent node path: " + target_path);
    ensure_instance_edit_will_save(target, root);
    if (node == target || node->is_ancestor_of(target))
        fail("Cannot move a node into itself or one of its descendants");

    Props props;
    if (is_2d) {
        props = {{"position_smoothing_enabled", "true"}, {"position", "Vector2(0, 0)"}};
        if (req.smoothing)
            props["position_smoothing_speed"] = num(*req.smoothing);
    }
    std::vector<Change> changes;
    const std::vector<std::string> applied = plan_node_changes(node, props, changes);
    const int32_t old_index = node->get_index(false);
    // move_child positions do not count internal children.
    const int32_t position = static_cast<int32_t>(target->get_child_count(false));
    UndoAction action("Camera Follow", root);
    if (current_parent != target) {
        action->add_do_method(node, "reparent", target, true);
        action->add_do_method(target, "move_child", node, position);
    }
    for (const Change &c : changes)
        action->add_do_property(node, to_godot(c.name), c.value);
    if (current_parent != target) {
        action->add_undo_method(node, "reparent", current_parent, true);
        action->add_undo_method(current_parent, "move_child", node, old_index);
    }
    for (const Change &c : changes)
        action->add_undo_property(node, to_godot(c.name), c.old);
    action.commit();
    mark_unsaved();
    return node_result(root, node, applied);
}

proto::WorkflowNodeResult camera_current(const proto::AnimatedSpriteNodeRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    Camera2D *camera_2d = Object::cast_to<Camera2D>(node);
    if (camera_2d == nullptr && Object::cast_to<Camera3D>(node) == nullptr)
        fail("Node at " + req.node_path + " is not a camera");
    ensure_instance_edit_will_save(node, root);
    std::vector<Change> changes;
    plan_node_changes(node, {{camera_2d != nullptr ? "enabled" : "current", "true"}}, changes);
    UndoAction action("Make Camera Current", root);
    add_changes(action, changes);
    if (camera_2d != nullptr)
        action->add_do_method(camera_2d, "make_current");
    action.commit();
    mark_unsaved();
    return node_result(root, node, {"current"});
}

proto::CameraListResult camera_list() {
    Node *root = edited_scene_root();
    proto::CameraListResult r;
    std::function<void(Node *)> walk = [&](Node *node) {
        if (Camera2D *c = Object::cast_to<Camera2D>(node))
            r.cameras.push_back({editor_path(root, node), "Camera2D", c->is_current()});
        else if (Camera3D *c3 = Object::cast_to<Camera3D>(node))
            r.cameras.push_back({editor_path(root, node), "Camera3D", c3->is_current()});
        for (int64_t i = 0; i < node->get_child_count(); ++i)
            walk(node->get_child(i));
    };
    walk(root);
    return r;
}

// ---------------------------------------------------------------------------
// Audio

std::optional<double> audio_length(const std::optional<std::string> &path) {
    if (!path || trim(*path).empty())
        return std::nullopt;
    Ref<AudioStream> stream = load_resource(res_path(*path), "AudioStream");
    if (stream.is_null())
        return std::nullopt;
    return stream->get_length();
}

proto::AudioCreateResult audio_create(const proto::AudioCreateRequest &req) {
    const std::string d = lower(req.dimension);
    std::string type;
    if (d == "1d" || d.empty())
        type = "AudioStreamPlayer";
    else if (d == "2d")
        type = "AudioStreamPlayer2D";
    else if (d == "3d")
        type = "AudioStreamPlayer3D";
    else
        fail("dimension must be 1d, 2d, or 3d");
    Props props(req.properties.begin(), req.properties.end());
    if (req.volume_db)
        props["volume_db"] = num(*req.volume_db);
    if (req.pitch_scale)
        props["pitch_scale"] = num(*req.pitch_scale);
    if (req.autoplay)
        props["autoplay"] = "true";
    if (req.bus)
        props["bus"] = string_literal(*req.bus);
    const std::string stream_path = trim(req.stream_path.value_or(""));
    proto::AudioCreateResult r;
    r.node = create_node(req.parent_path, req.name, type, props, [&](Node *node, std::vector<std::string> &applied) {
        if (stream_path.empty())
            return;
        const Dictionary info = find_property(node, "stream");
        node->set("stream", resource_for_property(info, "stream", load_path(stream_path)));
        applied.push_back("stream");
    });
    r.stream_path = req.stream_path;
    r.length = audio_length(req.stream_path);
    return r;
}

/// The player of the editor preview (audioPreviewPlayer in Swift).
uint64_t g_preview_player = 0;

void stop_preview() {
    if (Object *o = g_preview_player != 0 ? ObjectDB::get_instance(g_preview_player) : nullptr) {
        if (AudioStreamPlayer *p = Object::cast_to<AudioStreamPlayer>(o)) {
            p->stop();
            p->queue_free();
        }
    }
    g_preview_player = 0;
}

proto::AudioPreviewResult audio_preview(const proto::AudioPreviewRequest &req, bool headless) {
    stop_preview();
    if (lower(req.action) != "play")
        return {};
    Ref<AudioStream> stream;
    std::optional<std::string> stream_path;
    const std::string sp = trim(req.stream_path.value_or(""));
    const std::string np = trim(req.node_path.value_or(""));
    if (!sp.empty()) {
        const std::string path = load_path(sp);
        stream = load_resource(path, "AudioStream");
        if (stream.is_null())
            fail("Could not load audio stream: " + path);
        stream_path = path;
    } else if (!np.empty()) {
        const auto [root, node] = workflow_node(np);
        stream = node->get("stream");
        if (stream.is_null())
            fail(np + " has no audio stream");
        if (!stream->get_path().is_empty())
            stream_path = to_std(stream->get_path());
    } else {
        fail("Provide a stream path or a node path");
    }
    // A headless editor has no audio output, so a preview plays nothing.
    if (headless)
        throw RpcError(err::UnsupportedHeadless, "audio preview is not available in a headless editor");
    AudioStreamPlayer *player = memnew(AudioStreamPlayer);
    player->set_stream(stream);
    EditorInterface::get_singleton()->get_base_control()->add_child(player);
    player->play();
    g_preview_player = player->get_instance_id();
    proto::AudioPreviewResult r;
    r.playing = true;
    r.stream_path = stream_path;
    r.length = stream->get_length();
    return r;
}

/// Case-insensitive glob with * and ? (XogotProjectFiles.globMatches).
bool glob_matches(const std::string &text, const std::string &pattern) {
    const std::string t = lower(text), p = lower(pattern);
    std::size_t ti = 0, pi = 0, star = std::string::npos, mark = 0;
    while (ti < t.size()) {
        if (pi < p.size() && (p[pi] == '?' || p[pi] == t[ti])) {
            ++ti;
            ++pi;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = ti;
        } else if (star != std::string::npos) {
            pi = star + 1;
            ti = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*')
        ++pi;
    return pi == p.size();
}

/// Depth-first walk of res://, sorted by name. `visit` returns false to stop.
bool walk_project(const String &dir, const std::function<bool(const String &)> &visit) {
    if (FileAccess::file_exists(dir.ends_with("/") ? dir + String(".gdignore") : dir + String("/.gdignore")))
        return true;
    Ref<DirAccess> da = DirAccess::open(dir);
    if (da.is_null() || da->list_dir_begin() != OK)
        return true;
    std::vector<std::pair<String, bool>> entries;
    for (String name = da->get_next(); !name.is_empty(); name = da->get_next()) {
        if (name != "." && name != "..")
            entries.emplace_back(name, da->current_is_dir());
    }
    da->list_dir_end();
    std::sort(entries.begin(), entries.end(),
              [](const auto &a, const auto &b) { return a.first.nocasecmp_to(b.first) < 0; });
    for (const auto &[name, is_dir] : entries) {
        if (is_dir && (name == ".godot" || name == ".import"))
            continue;
        const String full = dir.ends_with("/") ? dir + name : dir + String("/") + name;
        if (is_dir) {
            if (!walk_project(full, visit))
                return false;
        } else if (!visit(full)) {
            return false;
        }
    }
    return true;
}

proto::AudioListResult audio_list(const proto::FileSearchRequest &req) {
    const std::string name = trim(req.name.value_or(""));
    const std::string path_filter = lower(trim(req.path.value_or("")));
    std::set<std::string> extensions;
    for (const auto &e : req.extensions) {
        std::string x = lower(e);
        const auto b = x.find_first_not_of(". ");
        const auto end = x.find_last_not_of(". ");
        if (b != std::string::npos)
            extensions.insert(x.substr(b, end - b + 1));
    }
    const std::int64_t limit = req.limit > 0 ? req.limit : 500;
    EditorFileSystem *efs = EditorInterface::get_singleton()->get_resource_filesystem();
    ClassDBSingleton *classdb = ClassDBSingleton::get_singleton();
    proto::AudioListResult r;
    walk_project(String("res://"), [&](const String &gpath) {
        if (!name.empty() && !glob_matches(to_std(gpath.get_file()), name))
            return true;
        if (!path_filter.empty() && lower(to_std(gpath)).find(path_filter) == std::string::npos)
            return true;
        if (!extensions.empty() && !extensions.count(lower(to_std(gpath.get_extension()))))
            return true;
        const String type = efs != nullptr ? efs->get_file_type(gpath) : String();
        if (type.is_empty() || (type != String("AudioStream") && !classdb->is_parent_class(type, "AudioStream")))
            return true;
        if (static_cast<std::int64_t>(r.streams.size()) >= limit)
            return false;
        proto::AudioStreamEntry entry;
        entry.path = to_std(gpath);
        entry.type = to_std(type);
        entry.length = audio_length(entry.path);
        r.streams.push_back(entry);
        return true;
    });
    return r;
}

// ---------------------------------------------------------------------------
// CSG

std::string csg_operation(const std::string &raw) {
    const std::string op = lower(raw);
    if (op == "union")
        return "0";
    if (op == "intersection" || op == "intersect")
        return "1";
    if (op == "subtraction" || op == "subtract")
        return "2";
    fail("Unknown CSG operation '" + raw + "'; use union, intersection, or subtraction");
}

proto::WorkflowNodeResult csg_create(const proto::CSGCreateRequest &req) {
    static const std::map<std::string, std::string> shapes = {
        {"box", "CSGBox3D"},       {"sphere", "CSGSphere3D"},     {"cylinder", "CSGCylinder3D"},
        {"torus", "CSGTorus3D"},   {"polygon", "CSGPolygon3D"},   {"mesh", "CSGMesh3D"}};
    const auto it = shapes.find(lower(req.shape));
    if (it == shapes.end())
        fail("Unknown CSG shape '" + req.shape + "'; use box, sphere, cylinder, torus, polygon, or mesh");
    Props props(req.properties.begin(), req.properties.end());
    if (req.operation)
        props["operation"] = csg_operation(*req.operation);
    return create_node(req.parent_path, req.name.value_or(it->second), it->second, props);
}

proto::WorkflowNodeResult csg_set_operation(const proto::CSGOperationRequest &req) {
    const auto [root, node] = workflow_node(req.node_path);
    if (!node->is_class("CSGShape3D"))
        fail("Node at " + req.node_path + " is not a CSG shape");
    const auto applied =
        set_node_properties(root, node, {{"operation", csg_operation(req.operation)}}, "Set CSG Operation");
    return node_result(root, node, applied);
}

} // namespace

void register_workflow_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::uiAnchor>(ui_anchor);
    d.on<proto::method::uiText>(ui_text);
    d.on<proto::method::uiBuild>(ui_build);
    d.on<proto::method::uiDraw>(ui_draw);
    d.on<proto::method::uiOverride>(ui_override);
    d.on<proto::method::themeSet>(theme_set);
    d.on<proto::method::themeStyleBox>(theme_style_box);
    d.on<proto::method::themeApply>([](const proto::ThemeApplyRequest &req) {
        return resource_set(req.node_path, "theme", req.clear ? std::nullopt : req.theme_path, req.clear,
                            std::nullopt);
    });
    d.on<proto::method::materialCreate>(material_create);
    d.on<proto::method::materialInfo>(material_info);
    d.on<proto::method::materialAssign>(material_assign);
    d.on<proto::method::particlesCreate>(particles_create);
    d.on<proto::method::particlesConfigure>(particles_configure);
    d.on<proto::method::particlesDrawPass>(particles_draw_pass);
    d.on<proto::method::particlesRestart>(particles_restart);
    d.on<proto::method::particlesInfo>(particles_info);
    d.on<proto::method::cameraCreate>(camera_create);
    d.on<proto::method::cameraSet>(camera_set);
    d.on<proto::method::cameraFollow>(camera_follow);
    d.on<proto::method::cameraCurrent>(camera_current);
    d.on<proto::method::cameraList>([](const proto::Empty &) { return camera_list(); });
    d.on<proto::method::audioCreate>(audio_create);
    XoEditorPlugin *p = &plugin;
    d.on<proto::method::audioPreview>(
        [p](const proto::AudioPreviewRequest &req) { return audio_preview(req, p->descriptor().headless); });
    d.on<proto::method::audioList>(audio_list);
    d.on<proto::method::csgCreate>(csg_create);
    d.on<proto::method::csgOperation>(csg_set_operation);
}

} // namespace xo
