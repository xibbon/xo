#include "editor_util.hpp"
#include "variant_literal.hpp"

#include <cstring>

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/tab_bar.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/node_path.hpp>

using namespace godot;

namespace xo {

std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

void fail(const std::string &message) { throw RpcError(err::Generic, message); }

// ---------------------------------------------------------------------------
// Scene and nodes

Node *edited_scene_root() {
    Node *root = EditorInterface::get_singleton()->get_edited_scene_root();
    if (root == nullptr)
        fail("No scene open");
    return root;
}

Node *resolve_node(const std::string &path, Node *root) {
    if (root == nullptr)
        return nullptr;
    std::string p = trim(path);
    std::size_t i = 0;
    while (i < p.size() && p[i] == '/')
        ++i;
    p = p.substr(i);
    if (p.empty() || p == ".")
        return root;
    return root->get_node_or_null(NodePath(to_godot(p)));
}

Node *require_node(const std::string &path, Node *root) {
    Node *node = resolve_node(path, root);
    if (node == nullptr)
        fail("Node not found: " + path);
    return node;
}

std::string editor_path(Node *root, Node *node) {
    if (node == nullptr || root == nullptr || node == root)
        return "/";
    const std::string raw = to_std(String(root->get_path_to(node)));
    if (raw.empty() || raw == ".")
        return "/";
    return raw[0] == '/' ? raw : "/" + raw;
}

std::pair<std::string, std::string> split_creation_path(const std::string &path) {
    std::string p = trim(path);
    if (p.empty() || p[0] != '/')
        fail("Node path must be absolute");
    while (p.size() > 1 && p.back() == '/')
        p.pop_back();
    if (p == "/")
        fail("Node path must include a node name");
    const auto slash = p.rfind('/');
    const std::string name = trim(p.substr(slash + 1));
    if (name.empty())
        fail("Node path must include a node name");
    return {slash == 0 ? "/" : p.substr(0, slash), name};
}

void ensure_instance_edit_will_save(Node *node, Node *root) {
    // PackedScene saves the nodes that the edited scene owns, and children
    // added under an instance root. Every parent must be saved too.
    for (Node *current = node; current != nullptr && current != root; current = current->get_parent()) {
        if (current->get_owner() == root)
            continue;
        Node *owner = current->get_owner();
        if (owner != nullptr && root->is_editable_instance(owner))
            continue;
        fail("Changes to " + editor_path(root, current) +
             " will not be saved. Enable Editable Children for its scene instance before editing this node.");
    }
}

void set_owner_recursive(Node *node, Node *owner) {
    if (node == nullptr)
        return;
    if (node != owner && node->get_owner() == nullptr)
        node->set_owner(owner);
    // Nodes inside an instanced scene keep their owner (the instance root).
    if (!node->get_scene_file_path().is_empty() && node != owner)
        return;
    for (int64_t i = 0; i < node->get_child_count(); ++i)
        set_owner_recursive(node->get_child(i), owner);
}

// ---------------------------------------------------------------------------
// Values

Variant parse_variant(const std::string &raw, const std::string &field, const std::string &expected_type) {
    const std::string t = trim(raw);
    if (t.empty())
        fail(field + " may not be empty");
    const NormalizedVariantLiteral norm = normalize_variant_literal(t);
    const String text = to_godot(norm.text);
    if (!norm.text.empty() && norm.text[0] == '#' && Color::html_is_valid(text))
        return Color::html(text);
    Variant value = UtilityFunctions::str_to_var(text);
    if (value.get_type() == Variant::NIL && norm.text != "null") {
        std::string msg = "Could not parse " + field + " value '" + raw + "'";
        if (!expected_type.empty()) {
            msg += " as " + expected_type;
            if (auto ex = variant_example_for_type(expected_type))
                msg += " (example: " + *ex + ")";
        }
        fail(msg);
    }
    return value;
}

std::string variant_text(const Variant &value) { return to_std(UtilityFunctions::var_to_str(value)); }

std::string variant_type_name(const Variant &value) {
    if (value.get_type() == Variant::OBJECT) {
        Object *o = value;
        return o == nullptr ? "Object" : to_std(o->get_class());
    }
    return to_std(Variant::get_type_name(value.get_type()));
}

// ---------------------------------------------------------------------------
// Undo

EditorUndoRedoManager *undo_redo() { return EditorInterface::get_singleton()->get_editor_undo_redo(); }

UndoAction::UndoAction(const std::string &name, Object *context, UndoRedo::MergeMode merge)
    : manager_(undo_redo()) {
    manager_->create_action(to_godot(name), merge, context);
}

UndoAction::~UndoAction() {
    if (!committed_)
        manager_->commit_action(false);
}

void UndoAction::commit(bool execute) {
    if (committed_)
        return;
    committed_ = true;
    manager_->commit_action(execute);
}

// ---------------------------------------------------------------------------
// Project files

std::string res_path(const std::string &path) {
    std::string p = trim(path);
    if (p.empty())
        fail("Path may not be empty");
    if (p.rfind("res://", 0) == 0 || p.rfind("user://", 0) == 0)
        return p;
    while (!p.empty() && p[0] == '/')
        p.erase(0, 1);
    return "res://" + p;
}

void ensure_inside_project(const std::string &res) {
    if (res.rfind("res://", 0) != 0)
        fail("Path must be inside the project (res://): " + res);
    const String simplified = to_godot(res).simplify_path();
    if (!simplified.begins_with("res://") || simplified.contains("/../") || simplified.ends_with("/.."))
        fail("Path must be inside the project (res://): " + res);
}

std::string global_path(const std::string &res) {
    return to_std(ProjectSettings::get_singleton()->globalize_path(to_godot(res)));
}

std::optional<PackedStringArray> unsaved_scene_paths() {
    EditorInterface *ei = EditorInterface::get_singleton();
    if (has_method(ei, "get_unsaved_scenes"))
        return PackedStringArray(ei->call("get_unsaved_scenes"));
    Control *base = ei->get_base_control();
    if (base == nullptr)
        return std::nullopt;
    const TypedArray<Node> found = base->find_children("*", "EditorSceneTabs", true, false);
    if (found.is_empty())
        return std::nullopt;
    const TypedArray<Node> bars = Object::cast_to<Node>(found[0])->find_children("*", "TabBar", true, false);
    if (bars.is_empty())
        return std::nullopt;
    TabBar *tabs = Object::cast_to<TabBar>(bars[0]);
    const PackedStringArray open = ei->get_open_scenes();
    // An empty tab has no scene, and then the order does not match.
    if (tabs == nullptr || tabs->get_tab_count() != open.size())
        return std::nullopt;
    PackedStringArray out;
    for (int32_t i = 0; i < tabs->get_tab_count(); ++i) {
        if (tabs->get_tab_title(i).ends_with("(*)"))
            out.push_back(open[i]);
    }
    return out;
}

void refresh_filesystem() {
    if (EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem())
        fs->scan();
}

bool filesystem_busy() {
    EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
    if (fs == nullptr)
        return false;
    if (fs->is_scanning())
        return true;
    if (has_method(fs, "is_importing"))
        return bool(fs->call("is_importing"));
    // Before 4.7: the editor has one ProgressDialog, and it moves to another
    // window when it opens, so look for it from the root each time.
    auto *tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
    if (tree == nullptr)
        return false;
    const TypedArray<Node> found = tree->get_root()->find_children("*", "ProgressDialog", true, false);
    for (int64_t i = 0; i < found.size(); ++i) {
        if (auto *dialog = Object::cast_to<CanvasItem>(found[i]); dialog != nullptr && dialog->is_visible())
            return true;
    }
    return false;
}

void update_file(const std::string &res) {
    EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
    if (fs == nullptr)
        return;
    // update_file adds or removes a file only in a folder that the editor
    // knows. A file in a new folder needs a scan.
    if (fs->get_filesystem_path(to_godot(res).get_base_dir()) != nullptr)
        fs->update_file(to_godot(res));
    else
        fs->scan();
}

std::string read_text_file(const std::string &res) {
    Ref<FileAccess> f = FileAccess::open(to_godot(res), FileAccess::READ);
    if (f.is_null())
        fail("Could not open file: " + res);
    const PackedByteArray bytes = f->get_buffer(static_cast<int64_t>(f->get_length()));
    return std::string(reinterpret_cast<const char *>(bytes.ptr()), static_cast<std::size_t>(bytes.size()));
}

void write_text_file(const std::string &res, const std::string &content) {
    const String path = to_godot(res);
    const String dir = path.get_base_dir();
    if (!DirAccess::dir_exists_absolute(dir) && DirAccess::make_dir_recursive_absolute(dir) != OK)
        fail("Could not create folder: " + to_std(dir));
    Ref<FileAccess> f = FileAccess::open(path, FileAccess::WRITE);
    if (f.is_null())
        fail("Could not write file: " + res);
    PackedByteArray bytes;
    bytes.resize(static_cast<int64_t>(content.size()));
    if (!content.empty())
        std::memcpy(bytes.ptrw(), content.data(), content.size());
    f->store_buffer(bytes);
    f->close();
}

} // namespace xo
