#!/usr/bin/env python3
"""End-to-end test of the scene verbs (xo scene ...)."""

import json

from harness import Editor, check, expect_error, finish, xo, xo_json

# An undoable change to the current scene, the same way the editor makes one.
RENAME_LABEL = """
func _run():
	var root = EditorInterface.get_edited_scene_root()
	var label = root.get_node("Label")
	var ur = EditorInterface.get_editor_undo_redo()
	ur.create_action("Rename Label", 0, root)
	ur.add_do_property(label, "name", "Title")
	ur.add_undo_property(label, "name", "Label")
	ur.commit_action()
"""

MOVE_ROOT = """
func _run():
	var root = EditorInterface.get_edited_scene_root()
	var ur = EditorInterface.get_editor_undo_redo()
	ur.create_action("Move Root", 0, root)
	ur.add_do_property(root, "position", Vector2(5, 5))
	ur.add_undo_property(root, "position", root.position)
	ur.commit_action()
"""


def run_script(ed, source):
    script = ed.work / "script.gd"
    script.write_text(source.strip() + "\n")
    return xo_json("eval", "--file", str(script))


def names(node):
    return [c["name"] for c in node.get("children", [])]


with Editor() as ed:
    r = xo_json("scene", "current")
    check("scene current", r == {"current_scene": "res://main.tscn"}, r)
    check("scene get (alias)", xo_json("scene", "get") == r)

    r = xo_json("scene", "tree")
    root = r["root_node"]
    check("scene tree", r["file_path"] == "res://main.tscn" and root["name"] == "Main" and root["type"] == "Node2D"
          and root["path"] == "/" and names(root) == ["Label"] and r["total_node_count"] == 2
          and r["returned_node_count"] == 2, r)
    check("scene tree child path", root["children"][0]["path"] == "/Label", r)
    r = xo_json("scene", "tree", "--depth", "0")
    check("scene tree --depth 0", "children" not in r["root_node"] and r["total_node_count"] == 1
          and r["root_node"]["child_count"] == 1, r)
    r = xo_json("scene", "tree", "--offset", "1")
    check("scene tree --offset 1", r["returned_node_count"] == 1 and r["root_node"]["name"] == "Main"
          and names(r["root_node"]) == ["Label"], r)
    r = xo_json("scene", "tree", "--limit", "1")
    check("scene tree --limit 1", r["returned_node_count"] == 1 and r["limit"] == 1, r)
    expect_error("scene tree --depth -1 is a usage error", ["scene", "tree", "--depth", "-1"], "--depth", code=64)
    table = xo("--output", "table", "scene", "tree").stdout.splitlines()
    check("scene tree table", table[0] == "path\tname\ttype\tdepth\tscript_path"
          and table[2].startswith("/Label\t  Label\tLabel\t1"), table)
    md = xo("--output", "markdown", "scene", "tree").stdout
    check("scene tree markdown", "| depth | infinity |" in md and "└─ Label (Label) [/Label]" in md, md)

    r = xo_json("scene", "list")
    check("scene list", r["current_scene"] == "res://main.tscn" and r["scenes"] == [
        {"path": "res://main.tscn", "is_open": True, "is_current": True, "is_saved": True}], r)
    table = xo("--output", "table", "scene", "list").stdout.splitlines()
    check("scene list table", table[0] == "current_scene\tres://main.tscn" and table[2] == "path\topen\tcurrent\tsaved",
          table)

    # Create: saved (default) and --unsaved.
    r = xo_json("scene", "create", "--path", "res://levels/level1.tscn", "--root-type", "2d", "--root-name", "Level")
    check("scene create", r["file_path"] == "res://levels/level1.tscn" and r["unsaved"] is False
          and r["root_node"]["name"] == "Level" and r["root_node"]["type"] == "Node2D", r)
    check("scene create writes the file", ed.path("levels/level1.tscn").exists())
    check("scene create makes it current", xo_json("scene", "current")["current_scene"] == "res://levels/level1.tscn")
    r = xo_json("scene", "new", "--path", "res://ui.tscn", "--root-type", "ui")
    check("scene new (alias) with a ui root", r["root_node"]["type"] == "Control" and r["root_node"]["name"] == "Control", r)
    expect_error("scene create on an existing file", ["scene", "create", "--path", "res://ui.tscn"], "A scene already exists")
    expect_error("scene create without --path", ["scene", "create"], "--path is required", code=64)
    expect_error("scene create with a bad type", ["scene", "create", "--path", "res://x.tscn", "--root-type", "NoSuchType"],
                 "Could not instantiate root type")
    expect_error("scene create with root none", ["scene", "create", "--path", "res://x.tscn", "--root-type", "none"],
                 "creates no root node")

    p = xo("scene", "create", "--unsaved", "--path", "res://draft.tscn", "--root-type", "Node3D", check=False)
    if "needs Godot 4.5" in p.stderr:
        # EditorInterface.add_root_node came in 4.5.
        print("[skip] scene create --unsaved (needs Godot 4.5+)")
        check("scene create --unsaved on 4.4 exits 1", p.returncode == 1, p.stderr)
        xo_json("scene", "create", "--path", "res://draft.tscn", "--root-type", "Node3D")
    else:
        r = json.loads(p.stdout)
        check("scene create --unsaved", r["unsaved"] is True and r["root_node"]["type"] == "Node3D", r)
        check("scene create --unsaved writes nothing", not ed.path("draft.tscn").exists())
        st = xo_json("scene", "state")
        check("scene state of the unsaved scene", st["unsaved"] is True, st)
        r = xo_json("scene", "save")
        check("scene save writes the remembered path",
              r["file_path"] == "res://draft.tscn" and ed.path("draft.tscn").exists(), r)
        check("scene state after save", xo_json("scene", "state")["unsaved"] is False)

    r = xo_json("scene", "list")
    paths = [s["path"] for s in r["scenes"]]
    check("scene list shows the open scenes", sorted(paths) == ["res://draft.tscn", "res://levels/level1.tscn",
                                                              "res://main.tscn", "res://ui.tscn"], r)
    r = xo_json("scene", "list", "--all")
    check("scene list --all", [s["path"] for s in r["scenes"]] == ["res://draft.tscn", "res://levels/level1.tscn",
                                                                   "res://main.tscn", "res://ui.tscn"], r)

    # Activate, open and state.
    r = xo_json("scene", "activate", "res://main.tscn")
    check("scene activate an open scene", r == {"current_scene": "res://main.tscn"}, r)
    r = xo_json("scene", "open", "res://ui.tscn")
    check("scene open (alias)", r == {"current_scene": "res://ui.tscn"}, r)
    expect_error("scene activate a missing file", ["scene", "activate", "res://missing.tscn"], "Scene file does not exist")
    xo_json("scene", "activate", "res://main.tscn")

    st = xo_json("scene", "state")
    check("scene state (clean)", st["path"] == "res://main.tscn" and st["title"] == "main" and st["unsaved"] is False
          and st["undo_count"] == 0 and st["undo_available"] is False and st["scenes"] == [] and st["history"] == [], st)
    run_script(ed, RENAME_LABEL)
    st = xo_json("scene", "state", "--all")
    check("scene state after an edit", st["unsaved"] is True and st["undo_count"] == 1 and st["undo_available"] is True
          and st["next_undo_action"] == "Rename Label" and st["redo_count"] == 0, st)
    check("scene state --all history", [h["name"] for h in st["history"]] == ["Rename Label", "The Beginning"]
          and st["history"][0]["is_current"] is True, st)
    current = [s for s in st["scenes"] if s["is_current"]]
    check("scene state --all scenes", len(st["scenes"]) == 4 and len(current) == 1
          and current[0]["path"] == "res://main.tscn" and current[0]["unsaved"] is True
          and current[0]["has_undo_history"] is True, st)
    table = xo("--output", "table", "scene", "state").stdout.splitlines()
    check("scene state table", "next_undo_action\tRename Label" in table, table)

    # Reload refuses unsaved changes without --force.
    expect_error("scene reload with unsaved changes", ["scene", "reload"], "pass --force")
    r = xo_json("scene", "reload", "--force")
    check("scene reload --force", r == {"current_scene": "res://main.tscn"}, r)
    check("scene reload discards the edit", names(xo_json("scene", "tree")["root_node"]) == ["Label"])
    expect_error("scene reload a missing file", ["scene", "reload", "res://missing.tscn"], "Scene not found")

    # Save and save-as.
    run_script(ed, RENAME_LABEL)
    r = xo_json("scene", "save")
    check("scene save", r["file_path"] == "res://main.tscn" and r["root_node"]["name"] == "Main"
          and r["root_node"]["child_count"] == 1, r)
    check("scene save writes the change", 'name="Title"' in ed.path("main.tscn").read_text())
    r = xo_json("scene", "save-as", "--path", "res://copies/main_copy.tscn")
    check("scene save-as", r["file_path"] == "res://copies/main_copy.tscn" and ed.path("copies/main_copy.tscn").exists(), r)
    check("scene save-as makes the copy current", xo_json("scene", "current")["current_scene"] == "res://copies/main_copy.tscn")
    # Godot 4.5+ keeps the old path for the tab after save-as, so it cannot
    # open main.tscn again. Godot 4.4 lists the new path, so it opens it.
    p = xo("scene", "activate", "res://main.tscn", check=False)
    if p.returncode == 0:
        check("scene activate the path before save-as opens it (4.4)",
              json.loads(p.stdout)["current_scene"] == "res://main.tscn", p.stdout)
        xo_json("scene", "activate", "res://copies/main_copy.tscn")
    else:
        check("scene activate the path before save-as", "Godot still lists" in p.stderr, p.stderr)

    # Extract.
    xo_json("eval", 'var n = Node2D.new(); n.name = "Ship"; var r = EditorInterface.get_edited_scene_root(); '
            'r.add_child(n); n.owner = r; var c = Sprite2D.new(); c.name = "Hull"; n.add_child(c); c.owner = r')
    r = xo_json("scene", "extract", "/Ship", "--path", "res://parts/ship.tscn")
    check("scene extract", r == {"node_path": "/Ship", "path": "res://parts/ship.tscn", "replaced": True}, r)
    text = ed.path("parts/ship.tscn").read_text() if ed.path("parts/ship.tscn").exists() else ""
    check("scene extract writes the subtree", 'name="Ship"' in text and 'name="Hull"' in text, text)
    tree = xo_json("scene", "tree")["root_node"]
    tree_layout = xo_json("scene", "tree", "--authored", "--layout")["root_node"]
    label_node = next((c for c in tree_layout.get("children", []) if c["name"] in ("Label", "Title")), None)
    check("scene tree --layout includes Control layout",
          label_node is not None and "layout" in label_node and "rect" in label_node["layout"], tree_layout)
    ship = [c for c in tree["children"] if c["name"] == "Ship"]
    check("scene extract replaces the node with an instance",
          len(ship) == 1 and ship[0].get("scene_file_path") == "res://parts/ship.tscn", tree)
    xo_json("eval", "EditorInterface.get_editor_undo_redo().get_history_undo_redo("
                   "EditorInterface.get_editor_undo_redo().get_object_history_id("
                   "EditorInterface.get_edited_scene_root())).undo()")
    tree = xo_json("scene", "tree")["root_node"]
    tree_layout = xo_json("scene", "tree", "--authored", "--layout")["root_node"]
    label_node = next((c for c in tree_layout.get("children", []) if c["name"] in ("Label", "Title")), None)
    check("scene tree --layout includes Control layout",
          label_node is not None and "layout" in label_node and "rect" in label_node["layout"], tree_layout)
    ship = [c for c in tree["children"] if c["name"] == "Ship"]
    check("scene extract is undoable", len(ship) == 1 and "scene_file_path" not in ship[0]
          and names(ship[0]) == ["Hull"], tree)
    r = xo_json("scene", "extract", "/Ship", "--path", "res://parts/ship2.tscn", "--copy-only")
    check("scene extract --copy-only", r["replaced"] is False and ed.path("parts/ship2.tscn").exists(), r)
    expect_error("scene extract the root", ["scene", "extract", "/", "--path", "res://r.tscn"], "Cannot extract the scene root")
    expect_error("scene extract a missing node", ["scene", "extract", "/Nope", "--path", "res://r.tscn"],
                 "Could not resolve node path")
    expect_error("scene extract a bad path", ["scene", "extract", "/Ship", "--path", "res://r.scn"], "ending in .tscn")
    expect_error("scene extract onto a file", ["scene", "extract", "/Ship", "--path", "res://parts/ship.tscn"],
                 "A scene already exists")
    expect_error("scene extract --replace --copy-only",
                 ["scene", "extract", "/Ship", "--path", "res://z.tscn", "--replace", "--copy-only"],
                 "cannot be used together", code=64)

    # Close. Save-as moved the main.tscn tab to main_copy.tscn.
    run_script(ed, MOVE_ROOT)
    p = xo("scene", "close", "res://ui.tscn", check=False)
    if "needs Godot 4.5" in p.stderr:
        # EditorInterface.close_scene came in 4.5.
        print("[skip] scene close (needs Godot 4.5+)")
        check("scene close on 4.4 exits 1", p.returncode == 1, p.stderr)
    else:
        r = json.loads(p.stdout)
        check("scene close another scene", r["closed_scene"] == "res://ui.tscn"
              and r["current_scene"] == "res://copies/main_copy.tscn" and r["saved_changes"] is False, r)
        check("scene close removes it from the list",
              "res://ui.tscn" not in [s["path"] for s in xo_json("scene", "list")["scenes"]])
        expect_error("scene close with unsaved changes", ["scene", "close"], "Use --save or --discard")
        r = xo_json("scene", "close", "--save")
        check("scene close --save", r["closed_scene"] == "res://copies/main_copy.tscn" and r["saved_changes"] is True, r)
        check("scene close --save wrote the file", 'name="Ship"' in ed.path("copies/main_copy.tscn").read_text())
        expect_error("scene close a scene that is not open", ["scene", "close", "res://ui.tscn"], "Scene is not open")
        expect_error("scene close --save --discard", ["scene", "close", "--save", "--discard"], "cannot be used together",
                     code=64)
        xo_json("scene", "create", "--unsaved", "--root-type", "2d")
        r = xo_json("scene", "close", "--discard")
        check("scene close --discard an untitled scene", r["closed_scene"] == "[unsaved]" and r["saved_changes"] is False, r)

    # Delete and rename.
    expect_error("scene delete an open scene", ["scene", "delete", "res://levels/level1.tscn"],
                 "Cannot delete an open scene")
    r = xo_json("scene", "rename", "res://parts/ship2.tscn", "res://parts/boat.tscn")
    check("scene rename", r == {"path": "res://parts/ship2.tscn", "new_path": "res://parts/boat.tscn"}, r)
    check("scene rename moves the file", ed.path("parts/boat.tscn").exists() and not ed.path("parts/ship2.tscn").exists())
    expect_error("scene rename onto a file", ["scene", "rename", "res://parts/boat.tscn", "res://parts/ship.tscn"],
                 "Destination scene file already exists")
    expect_error("scene rename a missing file", ["scene", "rename", "res://nope.tscn", "res://nope2.tscn"],
                 "Scene file does not exist")
    expect_error("scene rename an open scene", ["scene", "rename", "res://levels/level1.tscn", "res://main2.tscn"],
                 "Cannot rename an open scene")
    r = xo_json("scene", "delete", "res://parts/boat.tscn")
    check("scene delete", r == {"path": "res://parts/boat.tscn"} and not ed.path("parts/boat.tscn").exists(), r)
    expect_error("scene delete a missing file", ["scene", "delete", "res://parts/boat.tscn"], "Scene file does not exist")
    expect_error("scene delete a non-scene file", ["scene", "delete", "res://project.godot"], "Not a scene file")
    check("scene delete keeps project.godot", ed.path("project.godot").exists())
    expect_error("scene delete outside the project", ["scene", "delete", "res://../outside.tscn"],
                 "must be inside the project")
    expect_error("scene rename to a non-scene file", ["scene", "rename", "res://parts/ship.tscn", "res://parts/ship.gd"],
                 "Not a scene file")

finish()
