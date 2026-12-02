// scene requests (port of the scene* cases in Xogot/Mac/XogotRemoteControl.swift).
//
// Xogot keeps its own list of scene tabs. Stock Godot does not expose the tab
// list, so this file uses EditorInterface: get_open_scenes, get_edited_scene_root
// and open_scene_from_path (which also switches to a scene that is open). These
// calls came after 4.4 and are called by name when the engine has them:
// get_unsaved_scenes, get_open_scene_roots, add_root_node and close_scene.
#include <algorithm>
#include <functional>
#include <optional>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/container.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/menu_bar.hpp>
#include <godot_cpp/classes/node2d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/popup_menu.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/undo_redo.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

constexpr std::uint64_t kWaitMsec = 10000;

EditorInterface *editor() { return EditorInterface::get_singleton(); }

std::uint64_t now_msec() { return Time::get_singleton()->get_ticks_msec(); }

std::string current_scene_path() {
    Node *root = editor()->get_edited_scene_root();
    return root == nullptr ? "" : to_std(root->get_scene_file_path());
}

bool file_exists(const std::string &path) { return FileAccess::file_exists(to_godot(path)); }

/// One open scene tab. `tab_path` is the path that Godot keeps for the tab:
/// after EditorInterface.save_scene_as it still has the old path, and
/// get_open_scenes and get_unsaved_scenes report that path. `path` is the path
/// of the root node. The root is null when the engine cannot list the roots (4.4).
struct OpenScene {
    std::string path;
    std::string tab_path;
    Node *root = nullptr;
};

std::vector<OpenScene> open_scenes() {
    std::vector<OpenScene> out;
    EditorInterface *ei = editor();
    const PackedStringArray tab_paths = ei->get_open_scenes();
    if (has_method(ei, "get_open_scene_roots")) {
        Array roots = ei->call("get_open_scene_roots");
        const bool same_order = roots.size() == tab_paths.size();
        for (int64_t i = 0; i < roots.size(); ++i) {
            Node *root = Object::cast_to<Node>(static_cast<Object *>(roots[i]));
            if (root == nullptr)
                continue;
            const std::string path = to_std(root->get_scene_file_path());
            out.push_back({path, same_order ? to_std(tab_paths[i]) : path, root});
        }
        return out;
    }
    Node *current = ei->get_edited_scene_root();
    for (int64_t i = 0; i < tab_paths.size(); ++i) {
        const std::string path = to_std(tab_paths[i]);
        Node *root = current != nullptr && to_std(current->get_scene_file_path()) == path ? current : nullptr;
        out.push_back({path, path, root});
    }
    return out;
}

bool is_scene_open(const std::string &path) {
    if (path.empty())
        return false;
    for (const auto &s : open_scenes()) {
        if (s.path == path)
            return true;
    }
    return false;
}

/// True when Godot keeps `path` for a tab whose scene now has another path.
bool is_stale_tab_path(const std::string &path) {
    for (const auto &s : open_scenes()) {
        if (s.tab_path == path && s.path != path)
            return true;
    }
    return false;
}

/// True when the scene has unsaved changes. When the editor cannot tell
/// (see unsaved_scene_paths), only an untitled scene counts as unsaved.
bool scene_unsaved(const OpenScene &scene, const std::optional<PackedStringArray> &unsaved) {
    if (!unsaved)
        return scene.path.empty();
    return unsaved->has(to_godot(scene.tab_path));
}

std::optional<OpenScene> find_open_scene(Node *root, const std::string &path) {
    for (const auto &s : open_scenes()) {
        if ((root != nullptr && s.root == root) || (root == nullptr && !path.empty() && s.path == path))
            return s;
    }
    return std::nullopt;
}

bool current_scene_unsaved() {
    Node *root = editor()->get_edited_scene_root();
    if (root == nullptr)
        return false;
    auto scene = find_open_scene(root, "");
    if (!scene)
        scene = OpenScene{to_std(root->get_scene_file_path()), to_std(root->get_scene_file_path()), root};
    return scene_unsaved(*scene, unsaved_scene_paths());
}

std::string scene_title(const std::string &path) {
    if (path.empty())
        return "[unsaved]";
    return to_std(to_godot(path).get_file().get_basename());
}

/// Selects a Scene menu entry by its id. Stock Godot has no API to open an
/// empty scene tab; the Scene menu is the first menu of the editor title bar,
/// after the macOS application menu ("Apple", a system menu) when the editor
/// uses the global menu.
void press_scene_menu(int id) {
    Window *root = editor()->get_base_control()->get_tree()->get_root();
    TypedArray<Node> bars = root->find_children("*", "MenuBar", true, false);
    for (int64_t i = 0; i < bars.size(); ++i) {
        Node *bar = Object::cast_to<Node>(static_cast<Object *>(bars[i]));
        if (bar == nullptr || bar->get_parent() == nullptr || bar->get_parent()->get_class() != String("EditorTitleBar"))
            continue;
        for (int64_t c = 0; c < bar->get_child_count(); ++c) {
            PopupMenu *menu = Object::cast_to<PopupMenu>(bar->get_child(c));
            if (menu == nullptr || menu->is_system_menu())
                continue;
            if (menu->get_item_index(id) < 0)
                fail("The editor Scene menu does not have the expected entry");
            menu->emit_signal("id_pressed", id);
            return;
        }
    }
    fail("Could not find the editor Scene menu");
}

constexpr int kMenuNewScene = 0; // EditorNode FILE_NEW_SCENE / SCENE_NEW_SCENE

// ---------------------------------------------------------------------------
// Scene nodes

std::vector<std::string> persistent_groups(Node *node) {
    std::vector<std::string> out;
    const TypedArray<StringName> groups = node->get_groups();
    for (int64_t i = 0; i < groups.size(); ++i) {
        const std::string g = to_std(String(groups[i]));
        if (!g.empty() && g[0] != '_')
            out.push_back(g);
    }
    std::sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) {
        return to_godot(a).nocasecmp_to(to_godot(b)) < 0;
    });
    return out;
}

bool is_authored_node(Node *node, Node *root) {
    if (node == nullptr || root == nullptr)
        return false;
    if (node == root)
        return true;
    Node *owner = node->get_owner();
    if (owner == root)
        return true;
    return owner != nullptr && root->is_editable_instance(owner);
}

proto::ControlLayout control_layout(Control *c) {
    proto::ControlLayout l;
    const Rect2 r = c->get_rect();
    const Rect2 gr = c->get_global_rect();
    const Vector2 cms = c->get_custom_minimum_size();
    const Vector2 comb = c->get_combined_minimum_size();
    l.rect = {r.position.x, r.position.y, r.size.x, r.size.y};
    l.global_rect = {gr.position.x, gr.position.y, gr.size.x, gr.size.y};
    l.custom_minimum_size = {cms.x, cms.y};
    l.combined_minimum_size = {comb.x, comb.y};
    l.anchors = {c->get_anchor(SIDE_LEFT), c->get_anchor(SIDE_TOP), c->get_anchor(SIDE_RIGHT),
                 c->get_anchor(SIDE_BOTTOM)};
    l.offsets = {c->get_offset(SIDE_LEFT), c->get_offset(SIDE_TOP), c->get_offset(SIDE_RIGHT),
                 c->get_offset(SIDE_BOTTOM)};
    l.size_flags = {static_cast<std::int64_t>(c->get_h_size_flags()),
                    static_cast<std::int64_t>(c->get_v_size_flags())};
    l.container_managed = Object::cast_to<Container>(c->get_parent()) != nullptr;
    return l;
}

proto::SceneNode make_scene_node(Node *node, Node *root, bool authored = false, bool include_layout = false) {
    proto::SceneNode n;
    n.name = to_std(String(node->get_name()));
    n.type = to_std(node->get_class());
    n.path = editor_path(root, node);
    if (!node->get_scene_file_path().is_empty())
        n.scene_file_path = to_std(node->get_scene_file_path());
    Ref<Script> script = node->get_script();
    if (script.is_valid()) {
        n.script_path = to_std(script->get_path());
        const std::string global_name = to_std(String(script->get_global_name()));
        if (!global_name.empty())
            n.script_class_name = global_name;
        const std::string base_type = to_std(String(script->get_instance_base_type()));
        if (!base_type.empty())
            n.script_base_type = base_type;
    }
    n.groups = persistent_groups(node);
    if (authored) {
        std::int64_t count = 0;
        for (int64_t i = 0; i < node->get_child_count(false); ++i) {
            if (is_authored_node(node->get_child(i, false), root))
                ++count;
        }
        n.child_count = count;
    } else {
        n.child_count = node->get_child_count(false);
    }
    if (include_layout) {
        if (auto *ctrl = Object::cast_to<Control>(node))
            n.layout = control_layout(ctrl);
    }
    return n;
}

struct TreeWalk {
    std::int64_t offset = 0;
    std::optional<std::int64_t> limit;
    bool authored = false;
    bool layout = false;
    std::int64_t walked = 0;
    std::int64_t returned = 0;
    bool can_return_more() const { return !limit || returned < *limit; }
};

std::optional<proto::SceneNode> build_tree(Node *node, Node *root, std::int64_t depth,
                                           const std::optional<std::int64_t> &max_depth, TreeWalk &walk) {
    if (max_depth && depth > *max_depth)
        return std::nullopt;
    const std::int64_t index = walk.walked++;

    std::vector<proto::SceneNode> children;
    if (!max_depth || depth < *max_depth) {
        const bool include_internal = !walk.authored;
        for (int64_t i = 0; i < node->get_child_count(include_internal); ++i) {
            Node *child = node->get_child(i, include_internal);
            if (child == nullptr)
                continue;
            if (walk.authored && !is_authored_node(child, root))
                continue;
            if (auto c = build_tree(child, root, depth + 1, max_depth, walk))
                children.push_back(std::move(*c));
        }
    }

    const bool include_self = index >= walk.offset && walk.can_return_more();
    if (include_self)
        ++walk.returned;
    if (!include_self && children.empty())
        return std::nullopt;

    proto::SceneNode n = make_scene_node(node, root, walk.authored, walk.layout);
    if (!children.empty())
        n.children = std::move(children);
    return n;
}

proto::SceneCurrentResult snapshot_current_scene() {
    Node *root = edited_scene_root();
    proto::SceneCurrentResult r;
    r.file_path = to_std(root->get_scene_file_path());
    r.root_node = make_scene_node(root, root);
    return r;
}

proto::SceneCreateResult snapshot_created_scene(bool unsaved) {
    proto::SceneCreateResult r;
    r.unsaved = unsaved;
    Node *root = editor()->get_edited_scene_root();
    if (root != nullptr) {
        r.file_path = to_std(root->get_scene_file_path());
        r.root_node = make_scene_node(root, root);
    }
    return r;
}

// ---------------------------------------------------------------------------
// Waiting

/// Replies with finish() when ready() becomes true, checking once now and then
/// every frame. Fails with timeout_message after kWaitMsec.
void wait_then(XoEditorPlugin *p, const Reply &reply, std::function<bool()> ready, std::function<json()> finish,
               const std::string &timeout_message) {
    const std::uint64_t deadline = now_msec() + kWaitMsec;
    auto step = [=]() -> bool {
        try {
            if (ready()) {
                reply.ok(finish());
                return true;
            }
            if (now_msec() > deadline) {
                reply.fail(err::Generic, timeout_message);
                return true;
            }
        } catch (const RpcError &e) {
            reply.fail(e.code(), e.what(), e.data());
            return true;
        } catch (const std::exception &e) {
            reply.fail(err::Internal, e.what());
            return true;
        }
        return false;
    };
    if (!step())
        p->dispatcher().add_poller(step);
}

/// Opens a scene file, or switches to its tab when it is open. Replies with
/// finish() when it is the edited scene.
void open_scene_then(XoEditorPlugin *p, const Reply &reply, const std::string &raw_path,
                     std::function<json()> finish) {
    const std::string path = trim(raw_path);
    if (path.empty())
        fail("Scene path may not be empty");
    if (current_scene_path() == path) {
        reply.ok(finish());
        return;
    }
    if (!is_scene_open(path)) {
        if (is_stale_tab_path(path))
            fail("Godot still lists " + path +
                 " for a scene that was saved to another path; close that scene before opening " + path);
        if (!file_exists(path))
            fail("Scene file does not exist: " + path);
        if (!ResourceLoader::get_singleton()->exists(to_godot(path), "PackedScene"))
            fail("Not a scene file: " + path);
    }
    editor()->open_scene_from_path(to_godot(path));
    wait_then(p, reply, [path] { return current_scene_path() == path; }, finish,
              "Timed out waiting for scene '" + path + "' to open");
}

void ensure_parent_dir(const std::string &res) {
    const String dir = to_godot(global_path(res)).get_base_dir();
    if (!DirAccess::dir_exists_absolute(dir) && DirAccess::make_dir_recursive_absolute(dir) != OK)
        fail("Could not create scene directory: " + to_std(dir));
}

/// Saves the edited scene to its path (or to `path`) and replies when the file
/// is on disk and the scene is not unsaved.
void save_scene_then(XoEditorPlugin *p, const Reply &reply, const std::optional<std::string> &path,
                     std::function<json()> finish) {
    Node *root = edited_scene_root();
    std::string target = to_std(root->get_scene_file_path());
    if (path) {
        target = trim(*path);
        if (target.empty())
            fail("Scene path may not be empty");
    }
    if (target.empty())
        fail("The current scene does not have a file path set, so it cannot be saved");
    ensure_parent_dir(target);
    editor()->save_scene_as(to_godot(target), false);
    wait_then(
        p, reply,
        [target] { return file_exists(target) && current_scene_path() == target && !current_scene_unsaved(); },
        finish, "The scene was not saved at " + target);
}

// ---------------------------------------------------------------------------
// Create

std::optional<std::string> mapped_root_type(const std::string &type) {
    const String t = to_godot(type).to_lower();
    if (t == "3d" || t == "node3d")
        return "Node3D";
    if (t == "2d" || t == "node2d")
        return "Node2D";
    if (t == "ui" || t == "control")
        return "Control";
    return std::nullopt;
}

Node *instantiate_node_type(const std::string &type) {
    ClassDBSingleton *db = ClassDBSingleton::get_singleton();
    const StringName name = to_godot(type);
    if (db->class_exists(name)) {
        if (!db->can_instantiate(name) || !db->is_parent_class(name, "Node"))
            return nullptr;
        return Object::cast_to<Node>(static_cast<Object *>(db->instantiate(name)));
    }
    // A class_name from a project script.
    const TypedArray<Dictionary> classes = ProjectSettings::get_singleton()->get_global_class_list();
    for (int64_t i = 0; i < classes.size(); ++i) {
        const Dictionary c = classes[i];
        if (String(c["class"]) != String(name))
            continue;
        Ref<Script> script = ResourceLoader::get_singleton()->load(c["path"]);
        if (script.is_null() || !script->can_instantiate())
            return nullptr;
        Node *node = Object::cast_to<Node>(static_cast<Object *>(db->instantiate(script->get_instance_base_type())));
        if (node != nullptr)
            node->set_script(script);
        return node;
    }
    return nullptr;
}

/// Makes the root node for a new scene. Returns nullptr for "none" / "empty".
Node *instantiate_scene_root(const std::string &type, const std::string &name) {
    const String lower = to_godot(type).to_lower();
    if (lower == "none" || lower == "empty")
        return nullptr;
    const std::string class_name = mapped_root_type(type).value_or(type);
    Node *root = instantiate_node_type(class_name);
    if (root == nullptr)
        fail("Could not instantiate root type '" + type + "'");
    root->set_name(to_godot(name.empty() ? class_name : name));
    if (Control *control = Object::cast_to<Control>(root)) {
        control->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        control->set_h_grow_direction(Control::GROW_DIRECTION_BOTH);
        control->set_v_grow_direction(Control::GROW_DIRECTION_BOTH);
    }
    return root;
}

void create_scene(XoEditorPlugin *p, const proto::SceneCreateRequest &req, const Reply &reply) {
    const std::string path = trim(req.path);
    const std::string root_type = trim(req.root_type);
    const std::string root_name = trim(req.root_name);
    const bool unsaved = req.unsaved.value_or(false);

    if (root_type.empty())
        fail("Root type may not be empty");
    // An unsaved scene may be untitled; a saved one has nowhere to write without a path.
    if (!unsaved && path.empty())
        fail("Scene path may not be empty");
    if (!path.empty() && file_exists(path))
        fail("A scene already exists at " + path);

    if (unsaved) {
        EditorInterface *ei = editor();
        const bool empty_root = to_godot(root_type).to_lower() == "none" || to_godot(root_type).to_lower() == "empty";
        if (!empty_root && !has_method(ei, "add_root_node"))
            fail("--unsaved with a root node needs Godot 4.5 or later (EditorInterface.add_root_node)");
        Node *root = instantiate_scene_root(root_type, root_name);
        press_scene_menu(kMenuNewScene);
        Node *before = ei->get_edited_scene_root();
        if (before != nullptr) {
            if (root != nullptr)
                memdelete(root);
            fail("Could not open an empty scene tab");
        }
        if (root != nullptr) {
            // The path is kept on the root, so a later `xo scene save` writes there.
            if (!path.empty())
                root->set_scene_file_path(to_godot(path));
            ei->call("add_root_node", root);
            ei->mark_scene_as_unsaved();
        }
        reply.ok(json(snapshot_created_scene(true)));
        return;
    }

    Node *root = instantiate_scene_root(root_type, root_name);
    if (root == nullptr)
        fail("Root type '" + root_type +
             "' creates no root node, which cannot be saved. Use --unsaved to create an empty scene.");
    Ref<PackedScene> packed;
    packed.instantiate();
    const Error packed_rc = packed->pack(root);
    memdelete(root);
    if (packed_rc != OK)
        fail("Could not pack the new scene");
    ensure_parent_dir(path);
    const Error rc = ResourceSaver::get_singleton()->save(packed, to_godot(path));
    if (rc != OK)
        fail("Could not save the new scene at " + path + " (error " + std::to_string(rc) + ")");
    update_file(path);
    open_scene_then(p, reply, path, [] { return json(snapshot_created_scene(false)); });
}

// ---------------------------------------------------------------------------
// Close

/// A scene close runs over several frames: switch to the tab, save or check,
/// close, then switch back to the tab that was current before.
struct CloseJob {
    std::string target;         // "" for the current untitled scene
    std::string previous;       // the current scene path before the close
    ObjectID target_root;       // the root to close
    bool save = false;
    bool discard = false;
    bool was_unsaved = false;
    int stage = 0; // 0: switch, 1: save, 2: close, 3: wait a frame, 4: restore the previous tab
    std::uint64_t deadline = 0;
};

void close_scene(XoEditorPlugin *p, const proto::SceneCloseRequest &req, const Reply &reply) {
    EditorInterface *ei = editor();
    if (req.save && req.discard)
        fail("Save and discard cannot be used together");
    if (!has_method(ei, "close_scene"))
        fail("Closing a scene needs Godot 4.5 or later (EditorInterface.close_scene)");
    Node *current = ei->get_edited_scene_root();

    auto job = std::make_shared<CloseJob>();
    job->save = req.save;
    job->discard = req.discard;
    job->previous = current == nullptr ? "" : to_std(current->get_scene_file_path());
    if (req.path) {
        job->target = trim(*req.path);
        if (job->target.empty())
            fail("Scene path may not be empty");
        if (!is_scene_open(job->target))
            fail("Scene is not open: " + job->target);
        if (job->target != job->previous)
            ei->open_scene_from_path(to_godot(job->target));
    } else {
        if (current == nullptr)
            fail("No scene open");
        job->target = job->previous;
        job->target_root = ObjectID(current->get_instance_id());
    }
    job->deadline = now_msec() + kWaitMsec;

    auto restore_previous = [job]() {
        if (!job->previous.empty() && job->previous != job->target && is_scene_open(job->previous))
            editor()->open_scene_from_path(to_godot(job->previous));
    };

    auto step = [job, reply, restore_previous]() -> bool {
        try {
            EditorInterface *ei = editor();
            if (now_msec() > job->deadline) {
                restore_previous();
                reply.fail(err::Generic, "Timed out waiting for scene to close: " + job->target);
                return true;
            }
            if (job->stage == 0) {
                Node *root = ei->get_edited_scene_root();
                if (root == nullptr || (!job->target.empty() && to_std(root->get_scene_file_path()) != job->target))
                    return false;
                job->target_root = ObjectID(root->get_instance_id());
                job->was_unsaved = current_scene_unsaved();
                if (job->save && job->was_unsaved) {
                    if (job->target.empty())
                        throw RpcError(err::Generic, "The current scene does not have a file path set, so it cannot be saved");
                    ei->save_scene_as(to_godot(job->target), false);
                    job->stage = 1;
                    return false;
                }
                if (job->was_unsaved && !job->discard)
                    throw RpcError(err::Generic, "The scene has unsaved changes. Use --save or --discard to close it");
                job->stage = 1;
            }
            if (job->stage == 1) {
                if (job->save && job->was_unsaved && current_scene_unsaved())
                    return false;
                const Error rc = static_cast<Error>(static_cast<int64_t>(ei->call("close_scene")));
                if (rc != OK)
                    throw RpcError(err::Generic, "Could not close the scene (error " + std::to_string(rc) + ")");
                job->stage = 2;
            }
            if (job->stage == 2) {
                const bool gone = job->target.empty() ? !UtilityFunctions::is_instance_id_valid(job->target_root)
                                                      : !is_scene_open(job->target);
                if (!gone)
                    return false;
                // The editor selects another tab on a later frame. Wait for that
                // frame before the previous tab is selected again.
                job->stage = 3;
                return false;
            }
            if (job->stage == 3) {
                restore_previous();
                job->stage = 4;
                return false;
            }
            if (job->stage == 4) {
                if (!job->previous.empty() && job->previous != job->target && is_scene_open(job->previous) &&
                    current_scene_path() != job->previous)
                    return false;
                proto::SceneCloseResult r;
                r.closed_scene = job->target.empty() ? scene_title("") : job->target;
                r.current_scene = current_scene_path();
                r.saved_changes = job->save && job->was_unsaved;
                reply.ok(json(r));
                return true;
            }
        } catch (const RpcError &e) {
            restore_previous();
            reply.fail(e.code(), e.what(), e.data());
            return true;
        }
        return false;
    };
    if (!step())
        p->dispatcher().add_poller(step);
}

// ---------------------------------------------------------------------------
// State

proto::SceneStateResult scene_state(const proto::SceneStateRequest &req) {
    proto::SceneStateResult r;
    Node *root = editor()->get_edited_scene_root();
    r.path = root == nullptr ? "" : to_std(root->get_scene_file_path());
    r.title = root == nullptr ? "" : scene_title(r.path);
    r.unsaved = current_scene_unsaved();

    // The scene's own undo history. Rows run newest first: redo entries, then
    // undo entries, then "The Beginning". current_index is the boundary.
    std::vector<std::string> actions;
    std::int64_t current_action = -1;
    std::int64_t history_id = 0;
    if (root != nullptr) {
        EditorUndoRedoManager *manager = undo_redo();
        history_id = manager->get_object_history_id(root);
        if (UndoRedo *ur = manager->get_history_undo_redo(static_cast<int32_t>(history_id))) {
            for (int32_t i = 0; i < ur->get_history_count(); ++i)
                actions.push_back(to_std(ur->get_action_name(i)));
            current_action = ur->get_current_action();
        }
    }
    const auto count = static_cast<std::int64_t>(actions.size());
    const std::int64_t current_index = count - 1 - current_action;
    r.undo_count = current_action + 1;
    r.redo_count = count - r.undo_count;
    r.undo_available = r.undo_count > 0;
    r.redo_available = r.redo_count > 0;
    if (current_action >= 0)
        r.next_undo_action = actions[static_cast<std::size_t>(current_action)];
    if (current_action + 1 < count)
        r.next_redo_action = actions[static_cast<std::size_t>(current_action + 1)];

    if (req.all) {
        auto unsaved = unsaved_scene_paths();
        for (const auto &s : open_scenes()) {
            proto::SceneStateEntry e;
            e.path = s.path;
            e.title = scene_title(s.path);
            e.is_current = (s.root != nullptr && s.root == root) || (s.root == nullptr && !s.path.empty() && s.path == r.path);
            e.unsaved = scene_unsaved(s, unsaved);
            if (s.root != nullptr && !s.path.empty()) {
                EditorUndoRedoManager *manager = undo_redo();
                if (UndoRedo *ur = manager->get_history_undo_redo(manager->get_object_history_id(s.root)))
                    e.has_undo_history = ur->get_history_count() > 0;
            }
            if (!s.path.empty() && file_exists(s.path))
                e.modified_time = static_cast<std::int64_t>(FileAccess::get_modified_time(to_godot(s.path)));
            r.scenes.push_back(std::move(e));
        }
        for (std::int64_t row = 0; row <= count; ++row) {
            proto::UndoHistoryEntry e;
            e.index = row;
            e.history_id = history_id;
            e.is_global = false;
            e.is_beginning = row == count;
            e.name = e.is_beginning ? "The Beginning" : actions[static_cast<std::size_t>(count - 1 - row)];
            e.is_current = row == current_index;
            r.history.push_back(std::move(e));
        }
    }
    return r;
}

// ---------------------------------------------------------------------------
// List

void scan_scenes(const String &dir_path, std::vector<std::string> &out) {
    Ref<DirAccess> dir = DirAccess::open(dir_path);
    if (dir.is_null())
        return;
    dir->list_dir_begin();
    for (String file = dir->get_next(); !file.is_empty(); file = dir->get_next()) {
        if (file == "." || file == "..")
            continue;
        const String full = dir_path.path_join(file);
        if (dir->current_is_dir())
            scan_scenes(full, out);
        else if (file.ends_with(".tscn") || file.ends_with(".scn"))
            out.push_back(to_std(full));
    }
    dir->list_dir_end();
}

proto::SceneListResult scene_list(const proto::SceneListRequest &req) {
    proto::SceneListResult r;
    r.current_scene = current_scene_path();
    const auto open = open_scenes();
    auto unsaved = unsaved_scene_paths();
    std::vector<std::string> paths;
    if (req.all) {
        if (DirAccess::open("res://").is_null())
            fail("Could not enumerate project files");
        scan_scenes("res://", paths);
        std::sort(paths.begin(), paths.end(), [](const std::string &a, const std::string &b) {
            return to_godot(a).nocasecmp_to(to_godot(b)) < 0;
        });
    } else {
        for (const auto &s : open)
            paths.push_back(s.path);
    }
    for (const auto &path : paths) {
        proto::SceneListEntry e;
        e.path = path;
        auto scene = std::find_if(open.begin(), open.end(), [&](const OpenScene &s) { return s.path == path; });
        e.is_open = scene != open.end();
        e.is_current = path == r.current_scene;
        if (e.is_open && unsaved)
            e.is_saved = !scene_unsaved(*scene, unsaved);
        r.scenes.push_back(std::move(e));
    }
    return r;
}

// ---------------------------------------------------------------------------
// Extract

void localize_resources(Node *original, Node *copied, std::map<std::uint64_t, Ref<Resource>> &localized) {
    const TypedArray<Dictionary> props = original->get_property_list();
    for (int64_t i = 0; i < props.size(); ++i) {
        const Dictionary info = props[i];
        if ((static_cast<int64_t>(info["usage"]) & PROPERTY_USAGE_STORAGE) == 0)
            continue;
        const StringName name = info["name"];
        const Variant value = original->get(name);
        if (value.get_type() != Variant::OBJECT)
            continue;
        Ref<Resource> resource = value;
        if (resource.is_null())
            continue;
        const String path = resource->get_path();
        if (!path.is_empty() && !path.contains("::"))
            continue; // a standalone resource file stays linked
        Ref<Resource> copy;
        auto it = localized.find(resource->get_instance_id());
        if (it != localized.end()) {
            copy = it->second;
        } else {
            copy = resource->duplicate(true);
            if (copy.is_null() || copy == resource)
                fail("Could not copy local resource " + to_std(String(name)) + " on " + to_std(String(original->get_name())));
            copy->set_path("");
            localized[resource->get_instance_id()] = copy;
        }
        copied->set(name, copy);
    }
}

void prepare_copy(Node *original, Node *source, Node *copy, Node *root,
                  std::map<std::uint64_t, Ref<Resource>> &localized) {
    Node *copied = original == source ? copy : copy->get_node_or_null(source->get_path_to(original));
    if (copied == nullptr)
        fail("Could not copy node " + to_std(String(original->get_name())));
    if (original == source || original->get_owner() == root)
        localize_resources(original, copied, localized);
    for (int64_t i = 0; i < original->get_child_count(); ++i) {
        Node *child = original->get_child(i);
        if (child->get_owner() == root) {
            if (Node *c = copy->get_node_or_null(source->get_path_to(child)))
                c->set_owner(copy);
        }
        prepare_copy(child, source, copy, root, localized);
    }
}

void collect_owners(Node *node, std::vector<std::pair<Node *, Node *>> &out) {
    out.emplace_back(node, node->get_owner());
    for (int64_t i = 0; i < node->get_child_count(); ++i)
        collect_owners(node->get_child(i), out);
}

proto::SceneExtractResult extract_scene(const proto::SceneExtractRequest &req) {
    Node *root = edited_scene_root();
    const std::string node_path = trim(req.node_path);
    Node *source = resolve_node(node_path, root);
    if (source == nullptr)
        fail("Could not resolve node path: " + node_path);
    if (source == root)
        fail("Cannot extract the scene root node");
    Node *parent = source->get_parent();
    if (parent == nullptr || source->get_owner() != root)
        fail("The node must be owned by the current scene");

    const std::string path = trim(req.path);
    if (path.rfind("res://", 0) != 0 || path.size() < 5 || path.compare(path.size() - 5, 5, ".tscn") != 0)
        fail("The new scene path must be a res:// path ending in .tscn");
    if (path == to_std(root->get_scene_file_path()))
        fail("The extracted scene cannot use the current scene path");
    const String relative = to_godot(path.substr(6));
    const PackedStringArray parts = relative.split("/", true);
    bool bad = relative.is_empty();
    for (int64_t i = 0; i < parts.size(); ++i)
        bad = bad || parts[i].is_empty() || parts[i] == "." || parts[i] == "..";
    if (bad)
        fail("The new scene path has an invalid component");
    if (file_exists(path))
        fail("A scene already exists at " + path);

    Node *copy = source->duplicate(15);
    if (copy == nullptr)
        fail("Could not duplicate the node subtree");
    struct FreeCopy {
        Node *n;
        ~FreeCopy() { memdelete(n); }
    } free_copy{copy};

    // Node.duplicate keeps resource references. Local resources of the parent
    // scene become subresources of the new scene; resource files stay linked.
    std::map<std::uint64_t, Ref<Resource>> localized;
    prepare_copy(source, source, copy, root, localized);

    Ref<PackedScene> packed;
    packed.instantiate();
    if (packed->pack(copy) != OK)
        fail("Could not pack the node subtree into a scene");

    ensure_parent_dir(path);
    // Save beside the target first, check it, then move it into place.
    const std::string staging = path.substr(0, path.size() - 5) + ".extract-" +
                                std::to_string(Time::get_singleton()->get_ticks_usec()) + ".tscn";
    struct RemoveStaging {
        std::string p;
        ~RemoveStaging() {
            const String g = to_godot(global_path(p));
            if (FileAccess::file_exists(g))
                DirAccess::remove_absolute(g);
        }
    } remove_staging{staging};
    const Error rc = ResourceSaver::get_singleton()->save(packed, to_godot(staging));
    if (rc != OK)
        fail("Could not save the extracted scene: " + std::to_string(rc));
    const String root_path = root->get_scene_file_path();
    if (!root_path.is_empty()) {
        const String text = to_godot(read_text_file(staging));
        const String reference = "path=\"" + root_path;
        const PackedStringArray lines = text.split("\n");
        for (int64_t i = 0; i < lines.size(); ++i) {
            if (lines[i].begins_with("[ext_resource") && lines[i].contains(reference))
                fail("The extracted scene still refers to a resource in the current scene");
        }
    }
    if (file_exists(path))
        fail("Could not install the extracted scene at " + path + ": the file exists");
    if (DirAccess::rename_absolute(to_godot(global_path(staging)), to_godot(global_path(path))) != OK)
        fail("Could not install the extracted scene at " + path);

    if (req.replace) {
        Ref<PackedScene> loaded = ResourceLoader::get_singleton()->load(to_godot(path), "PackedScene",
                                                                         ResourceLoader::CACHE_MODE_REUSE);
        Node *instance = loaded.is_valid() ? loaded->instantiate(PackedScene::GEN_EDIT_STATE_INSTANCE) : nullptr;
        if (instance == nullptr) {
            DirAccess::remove_absolute(to_godot(global_path(path)));
            fail("Could not load an instance of the extracted scene");
        }
        instance->set_name(source->get_name());
        const int64_t index = source->get_index();
        std::vector<std::pair<Node *, Node *>> owners;
        collect_owners(source, owners);

        UndoAction action("Extract Scene", root);
        action->add_do_method(parent, "remove_child", source);
        action->add_do_method(parent, "add_child", instance);
        action->add_do_method(parent, "move_child", instance, index);
        action->add_do_method(instance, "set_owner", root);
        action->add_do_reference(instance);
        action->add_undo_method(parent, "remove_child", instance);
        action->add_undo_method(parent, "add_child", source);
        action->add_undo_method(parent, "move_child", source, index);
        for (const auto &[node, owner] : owners)
            action->add_undo_method(node, "set_owner", owner);
        action->add_undo_reference(source);
        action.commit();
        editor()->mark_scene_as_unsaved();
    }

    refresh_filesystem();
    proto::SceneExtractResult r;
    r.node_path = node_path;
    r.path = path;
    r.replaced = req.replace;
    return r;
}

// ---------------------------------------------------------------------------
// Files

/// A res:// scene file path (.tscn or .scn) that stays inside the project.
std::string checked_scene_path(const std::string &path) {
    const std::string p = res_path(path);
    ensure_inside_project(p);
    const String g = to_godot(p);
    if (!g.ends_with(".tscn") && !g.ends_with(".scn"))
        fail("Not a scene file (.tscn or .scn): " + p);
    return p;
}

} // namespace

void register_scene_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    XoEditorPlugin *p = &plugin;

    d.on<proto::method::sceneCurrent>([](const proto::Empty &) {
        proto::SceneCurrentNameResult r;
        r.current_scene = current_scene_path();
        return r;
    });

    d.on<proto::method::sceneList>([](const proto::SceneListRequest &req) { return scene_list(req); });

    d.on<proto::method::sceneState>([](const proto::SceneStateRequest &req) { return scene_state(req); });

    d.on<proto::method::sceneTree>([](const proto::SceneTreeRequest &req) {
        Node *root = edited_scene_root();
        TreeWalk walk;
        walk.offset = req.offset;
        walk.limit = req.limit;
        walk.authored = req.authored.value_or(false);
        walk.layout = req.layout.value_or(false);
        proto::SceneTreeResult r;
        r.root_node = build_tree(root, root, 0, req.depth, walk);
        r.file_path = to_std(root->get_scene_file_path());
        r.total_node_count = walk.walked;
        r.returned_node_count = walk.returned;
        r.offset = req.offset;
        r.limit = req.limit;
        r.depth = req.depth;
        return r;
    });

    d.on_async<proto::method::sceneOpen>([p](const proto::SceneOpenRequest &req, const Reply &reply) {
        open_scene_then(p, reply, req.path, [] { return json(snapshot_current_scene()); });
    });

    d.on_async<proto::method::sceneActivate>([p](const proto::SceneActivateRequest &req, const Reply &reply) {
        open_scene_then(p, reply, req.path, [] {
            proto::SceneCurrentNameResult r;
            r.current_scene = snapshot_current_scene().file_path;
            return json(r);
        });
    });

    d.on_async<proto::method::sceneClose>(
        [p](const proto::SceneCloseRequest &req, const Reply &reply) { close_scene(p, req, reply); });

    d.on_async<proto::method::sceneSave>([p](const proto::Empty &, const Reply &reply) {
        save_scene_then(p, reply, std::nullopt, [] { return json(snapshot_current_scene()); });
    });

    d.on_async<proto::method::sceneSaveAs>([p](const proto::SceneSaveAsRequest &req, const Reply &reply) {
        save_scene_then(p, reply, req.path, [] { return json(snapshot_current_scene()); });
    });

    d.on_async<proto::method::sceneCreate>(
        [p](const proto::SceneCreateRequest &req, const Reply &reply) { create_scene(p, req, reply); });

    d.on<proto::method::sceneExtract>([](const proto::SceneExtractRequest &req) { return extract_scene(req); });

    d.on<proto::method::sceneDelete>([](const proto::SceneDeleteRequest &req) {
        const std::string path = checked_scene_path(req.path);
        if (!file_exists(path))
            fail("Scene file does not exist: " + path);
        if (is_scene_open(path))
            fail("Cannot delete an open scene: " + path);
        if (DirAccess::remove_absolute(to_godot(global_path(path))) != OK)
            fail("Could not delete " + path);
        refresh_filesystem();
        proto::SceneFileMutationResult r;
        r.path = path;
        return r;
    });

    d.on<proto::method::sceneRename>([](const proto::SceneRenameRequest &req) {
        const std::string path = checked_scene_path(req.path);
        const std::string new_path = checked_scene_path(req.new_path);
        if (path == new_path)
            fail("New scene path must differ from the source path");
        if (!file_exists(path))
            fail("Scene file does not exist: " + path);
        if (file_exists(new_path))
            fail("Destination scene file already exists: " + new_path);
        if (is_scene_open(path))
            fail("Cannot rename an open scene: " + path);
        ensure_parent_dir(new_path);
        if (DirAccess::rename_absolute(to_godot(global_path(path)), to_godot(global_path(new_path))) != OK)
            fail("Could not rename " + path + " to " + new_path);
        refresh_filesystem();
        proto::SceneFileMutationResult r;
        r.path = path;
        r.new_path = new_path;
        return r;
    });

    d.on<proto::method::sceneReload>([](const proto::SceneReloadRequest &req) {
        const std::string script_arg = req.script ? trim(*req.script) : "";
        const std::string path_arg = req.path ? trim(*req.path) : "";
        if (!script_arg.empty()) {
            if (!path_arg.empty())
                fail("Provide either a scene path or --script, not both");
            const std::string target_script = res_path(script_arg);
            ensure_inside_project(target_script);
            std::function<bool(Node *)> tree_uses_script = [&](Node *node) -> bool {
                if (node == nullptr)
                    return false;
                Ref<Script> s = node->get_script();
                if (s.is_valid() && to_std(s->get_path()) == target_script)
                    return true;
                for (int64_t i = 0; i < node->get_child_count(true); ++i) {
                    if (tree_uses_script(node->get_child(i, true)))
                        return true;
                }
                return false;
            };
            const std::string prev_current = current_scene_path();
            const auto unsaved = unsaved_scene_paths();
            std::vector<std::string> reloaded;
            std::vector<std::string> skipped_unsaved;
            for (const OpenScene &scene : open_scenes()) {
                if (scene.path.empty())
                    continue;
                bool uses = scene.root != nullptr && tree_uses_script(scene.root);
                if (!uses && file_exists(scene.path)) {
                    try {
                        const std::string text = read_text_file(scene.path);
                        if (text.find(target_script) != std::string::npos)
                            uses = true;
                    } catch (...) {
                    }
                }
                if (!uses)
                    continue;
                if (scene_unsaved(scene, unsaved)) {
                    skipped_unsaved.push_back(scene.path);
                    continue;
                }
                editor()->reload_scene_from_path(to_godot(scene.path));
                reloaded.push_back(scene.path);
            }
            if (!prev_current.empty() && current_scene_path() != prev_current && is_scene_open(prev_current))
                editor()->open_scene_from_path(to_godot(prev_current));
            proto::SceneCurrentNameResult r;
            r.current_scene = current_scene_path();
            r.reloaded = std::move(reloaded);
            r.skipped_unsaved = std::move(skipped_unsaved);
            return r;
        }
        std::string path = path_arg;
        if (path.empty()) {
            path = current_scene_path();
            if (path.empty())
                fail("No saved scene is open; pass a scene path");
        }
        if (!file_exists(path))
            fail("Scene not found: " + path);
        auto scene = find_open_scene(nullptr, path);
        if (!req.force && scene && scene_unsaved(*scene, unsaved_scene_paths()))
            fail(path + " has unsaved changes; pass --force to discard them");
        editor()->reload_scene_from_path(to_godot(path));
        proto::SceneCurrentNameResult r;
        const std::string current = current_scene_path();
        r.current_scene = current.empty() ? path : current;
        return r;
    });
}

} // namespace xo
