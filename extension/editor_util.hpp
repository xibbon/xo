// Helpers that many handlers share: the edited scene, node paths, value
// literals, undo actions and project paths. They port the helpers at the end
// of Xogot/Mac/XogotRemoteControl.swift (editedSceneRoot, resolveEditorNode,
// editorScenePath, splitNodeCreationPath, parseVariantInput, ...).
//
// Everything here runs on the main thread.
#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <godot_cpp/classes/editor_undo_redo_manager.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/variant.hpp>

#include "godot_util.hpp"

namespace xo {

/// Removes spaces, tabs and line breaks at both ends.
std::string trim(const std::string &s);

/// A generic (code 1000) error with a message, the same as XogotRemoteControlError.
[[noreturn]] void fail(const std::string &message);

// ---------------------------------------------------------------------------
// Scene and nodes

/// The paths of the open scenes with unsaved changes (an untitled scene is
/// ""), or nothing when the editor cannot tell. Godot 4.5+ has
/// get_unsaved_scenes. On 4.4 the scene tabs tell: an unsaved scene has "(*)"
/// at the end of its title, and the tabs have the order of get_open_scenes.
std::optional<godot::PackedStringArray> unsaved_scene_paths();

/// The root of the scene in the active editor tab. Fails with "No scene open".
godot::Node *edited_scene_root();

/// Finds a node by its editor path: "/" or "" is the scene root, "/A/B" and
/// "A/B" are relative to the root. Returns nullptr when there is no match.
godot::Node *resolve_node(const std::string &path, godot::Node *root);

/// The same as resolve_node, but fails with "Node not found: <path>".
godot::Node *require_node(const std::string &path, godot::Node *root);

/// The editor path of a node: "/" for the root, otherwise "/A/B".
std::string editor_path(godot::Node *root, godot::Node *node);

/// Splits an absolute creation path "/Parent/Name" into ("/Parent", "Name").
std::pair<std::string, std::string> split_creation_path(const std::string &path);

/// Fails when a change to `node` would not be saved with the scene (the node
/// is inside a scene instance that does not have Editable Children on).
void ensure_instance_edit_will_save(godot::Node *node, godot::Node *root);

/// Sets the owner of `node` and of its descendants that have no owner, so
/// that PackedScene saves them.
void set_owner_recursive(godot::Node *node, godot::Node *owner);

// ---------------------------------------------------------------------------
// Values

/// Parses a Godot text literal ("Vector2(1, 2)", "3", "\"text\"", "#ff0000"),
/// normalizing unambiguous GDScript shorthands (`.5`, `Vector2.ZERO`, `Color("...")`).
/// When `expected_type` is non-empty, parse errors name the type and an example.
godot::Variant parse_variant(const std::string &raw, const std::string &field,
                             const std::string &expected_type = "");

/// The Godot text literal of a value (var_to_str).
std::string variant_text(const godot::Variant &value);

/// The type name of a value: "int", "Vector2", or the class name of an object.
std::string variant_type_name(const godot::Variant &value);

// ---------------------------------------------------------------------------
// Undo

godot::EditorUndoRedoManager *undo_redo();

/// One undoable editor action. The constructor creates the action; commit()
/// commits it. If the scope ends without commit() (an exception), the action
/// is committed empty so the manager is not left open.
class UndoAction {
public:
    explicit UndoAction(const std::string &name, godot::Object *context = nullptr,
                        godot::UndoRedo::MergeMode merge = godot::UndoRedo::MERGE_DISABLE);
    ~UndoAction();
    UndoAction(const UndoAction &) = delete;
    UndoAction &operator=(const UndoAction &) = delete;

    godot::EditorUndoRedoManager *operator->() const { return manager_; }
    void commit(bool execute = true);

private:
    godot::EditorUndoRedoManager *manager_;
    bool committed_ = false;
};

// ---------------------------------------------------------------------------
// Project files

/// Makes a project path absolute: "a/b.gd" and "/a/b.gd" become "res://a/b.gd".
/// "res://" and "user://" paths stay the same. Fails on an empty path.
std::string res_path(const std::string &path);

/// Fails unless the path is inside res:// (no "..").
void ensure_inside_project(const std::string &res);

/// The absolute file system path of a res:// or user:// path.
std::string global_path(const std::string &res);

/// Asks the editor to scan the project for changed files.
void refresh_filesystem();

/// True while the editor scans or imports files. In a windowed editor, the
/// import after a scan shows a progress dialog that runs frames, and
/// is_scanning() is already false then. So this also checks is_importing()
/// (Godot 4.7+) and the visibility of the editor's ProgressDialog.
bool filesystem_busy();

/// Tells the editor that one file changed (EditorFileSystem::update_file).
/// A file in a folder that the editor does not know yet starts a scan.
void update_file(const std::string &res);

/// Reads a text file. Fails with "Could not open file: <path>".
std::string read_text_file(const std::string &res);

/// Writes a text file and creates its folder. Fails on an I/O error.
void write_text_file(const std::string &res, const std::string &content);

} // namespace xo
