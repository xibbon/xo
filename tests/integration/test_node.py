#!/usr/bin/env python3
"""End-to-end test of the node verbs (xoCmdNode.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_node.py
"""

from harness import Editor, check, expect_error, finish, xo, xo_json

# Undoes the last action in the history of the edited scene.
UNDO = ("var ur = EditorInterface.get_editor_undo_redo()\n"
        "return ur.get_history_undo_redo(ur.get_object_history_id(EditorInterface.get_edited_scene_root())).undo()")


def undo():
    return xo_json("eval", UNDO).get("result") == "true"


def value_of(path, prop):
    r = xo_json("node", "property", "get", path, prop)
    return r["properties"][0]["value"]


def has_scene_tree():
    p = xo("call", "sceneTree", check=False)
    return "unknown method" not in p.stderr


def main():
    with Editor():
        # create
        r = xo_json("node", "create", "/Player", "--type", "CharacterBody2D")
        check("create a node", r == {"path": "/Player", "name": "Player", "type": "CharacterBody2D"}, r)
        r = xo_json("node", "create", "/Player/Sprite", "--type", "Sprite2D")
        check("create a child node", r["path"] == "/Player/Sprite", r)
        expect_error("create with an unknown type", ["node", "create", "/X", "--type", "NoSuchType"],
                     "Unknown Godot type 'NoSuchType'")
        expect_error("create needs --type or --scene-type", ["node", "create", "/X"],
                     "Provide exactly one of --type or --scene-type", code=64)
        expect_error("create under a missing parent", ["node", "create", "/Nope/X", "--type", "Node"],
                     "Could not resolve parent node path: /Nope")
        expect_error("create needs an absolute path", ["node", "create", "X", "--type", "Node"],
                     "Node path must be absolute")

        # an instanced scene
        r = xo_json("eval", 'var s = PackedScene.new()\nvar n = Node2D.new()\nn.name = "Enemy"\n'
                            's.pack(n)\nn.free()\nreturn ResourceSaver.save(s, "res://enemy.tscn")')
        check("write a scene to instance", r.get("result") == "0", r)
        r = xo_json("node", "create", "/Enemy1", "--scene-type", "res://enemy.tscn")
        check("create a scene instance", r.get("scene_file_path") == "res://enemy.tscn" and r["name"] == "Enemy1", r)
        expect_error("create from a missing scene", ["node", "create", "/E", "--scene-type", "res://none.tscn"],
                     "Could not load scene 'res://none.tscn'")

        # properties
        r = xo_json("node", "property", "list", "/Label")
        names = {p["name"]: p for p in r["properties"]}
        check("property list", r["node_path"] == "/Label" and "text" in names and names["text"]["type"] == "String", r)
        check("property list has no private names", not any(n.startswith("_") for n in names))
        check("property list shows object types", names.get("label_settings", {}).get("type") == "LabelSettings",
              names.get("label_settings"))
        r = xo_json("node", "property", "list")
        check("property list defaults to the root", r["node_path"] == "/" and r["properties"], r["node_path"])
        r = xo_json("node", "property", "get", "/Label", "text,visible")
        check("property get", r == {"node_path": "/Label", "properties": [
            {"name": "text", "value": "xo fixture"}, {"name": "visible", "value": "true"}]}, r)
        expect_error("property get with an unknown name", ["node", "property", "get", "/Label", "nope,text"],
                     "Unknown property name(s): nope")
        r = xo_json("node", "property", "set", "/Label", "text", '"hello"')
        check("property set", r == {"node_path": "/Label", "property_name": "text", "value": "hello"}, r)
        r = xo_json("node", "property", "set", "/Player", "position", "Vector2(5, 6)")
        check("property set a Vector2", r["value"] == "(5.0, 6.0)", r)
        check("undo property set", undo() and value_of("/Player", "position") == "(0.0, 0.0)")
        expect_error("property set with a wrong type", ["node", "property", "set", "/Player", "position", '"text"'],
                     "'position' on CharacterBody2D is Vector2, but the value parsed as String")
        expect_error("property set of an unknown property", ["node", "property", "set", "/Label", "nope", "1"],
                     "Unknown property name 'nope'")
        expect_error("property set that does not parse", ["node", "property", "set", "/Label", "text", "hello"],
                     "Could not parse property value 'hello'")
        expect_error("property set needs a value or --nil", ["node", "property", "set", "/Label", "text"],
                     "Provide either a VALUE or --nil", code=64)
        r = xo_json("node", "property", "set", "/Player/Sprite", "texture", "--nil")
        check("property set --nil", r["value"] == "", r)
        expect_error("property get on a missing node", ["node", "property", "get", "/Nope"],
                     "Could not resolve node path: /Nope")
        table = xo("--output", "table", "node", "property", "get", "/Label", "text").stdout.splitlines()
        check("property get table", table == ["node_path\t/Label", "", "name\tvalue", "text\thello"], table)

        # arrays
        xo_json("node", "create", "/Poly", "--type", "Polygon2D")
        r = xo_json("node", "array", "append", "/Poly", "polygons", "PackedInt32Array(0, 1, 2)")
        check("array append", r["property_name"] == "polygons" and "0, 1, 2" in r["value"], r)
        xo_json("node", "array", "append", "/Poly", "polygons", "PackedInt32Array(3, 4, 5)")
        r = xo_json("node", "array", "remove", "/Poly", "polygons", "--index", "0")
        check("array remove by index", "3, 4, 5" in r["value"] and "0, 1, 2" not in r["value"], r)
        r = xo_json("node", "array", "remove", "/Poly", "polygons", "--value", "PackedInt32Array(3, 4, 5)")
        check("array remove by value", r["value"] == "[]", r)
        check("undo array remove", undo() and "3, 4, 5" in value_of("/Poly", "polygons"))
        expect_error("array remove out of range", ["node", "array", "remove", "/Poly", "polygons", "--index", "9"],
                     "Array index 9 is out of range 0..<1")
        expect_error("array remove of a missing value",
                     ["node", "array", "remove", "/Poly", "polygons", "--value", "PackedInt32Array(7)"],
                     "Array value was not found")
        expect_error("array remove needs one of --index or --value",
                     ["node", "array", "remove", "/Poly", "polygons"], "Provide exactly one of --index or --value",
                     code=64)
        expect_error("array verbs need an Array", ["node", "array", "append", "/Label", "text", "1"],
                     "Property 'text' is not an Array")

        # groups
        r = xo_json("node", "group", "set", "/Player", "b, a,a")
        check("group set", r == {"node_path": "/Player", "groups": ["a", "b"]}, r)
        check("undo group set", undo() and xo_json("eval", "EditorInterface.get_edited_scene_root()"
                                                         ".get_node('Player').get_groups().size()")["result"] == "0")
        xo_json("node", "group", "set", "/Player", "a,b")
        if has_scene_tree():
            r = xo_json("node", "group", "add", "/Player", "enemies")
            check("group add", r["groups"] == ["a", "b", "enemies"], r)
            r = xo_json("node", "group", "remove", "/Player", "a")
            check("group remove", r["groups"] == ["b", "enemies"], r)
            r = xo_json("node", "group", "get", "/Player")
            check("group get", r == {"node_path": "/Player", "groups": ["b", "enemies"]}, r)
            r = xo_json("node", "find", "--type", "Sprite2D")
            check("find by type", [n["path"] for n in r] == ["/Player/Sprite"], r)
            r = xo_json("node", "find", "--regexi", "^PLAY")
            check("find by regex", [n["path"] for n in r] == ["/Player"] and "children" not in r[0], r)
            r = xo_json("node", "find", "--group", "enemies")
            check("find by group", [n["path"] for n in r] == ["/Player"], r)
            r = xo_json("node", "find", "--iname", "e", "--offset", "1", "--limit", "1")
            check("find with offset and limit", len(r) == 1, r)
            r = xo_json("node", "children", "/Player")
            check("children", [n["path"] for n in r] == ["/Player/Sprite"], r)
            r = xo_json("node", "children", "/", "--recurse")
            check("children --recurse", "/Player/Sprite" in [n["path"] for n in r], r)
            expect_error("children of a missing node", ["node", "children", "/Nope"],
                         "Could not resolve node path: /Nope")
        else:
            print("[skip] group add/remove/get, find, children: need sceneTree")
        expect_error("find with a bad regex", ["node", "find", "--regex", "("], "invalid regular expression", code=64)

        # duplicate, rename, move, delete
        r = xo_json("node", "duplicate", "/Player", "/Player2")
        check("duplicate", r == {"path": "/Player2", "name": "Player2", "type": "CharacterBody2D"}, r)
        r = xo_json("eval", "EditorInterface.get_edited_scene_root().get_node('Player2/Sprite').owner.name")
        check("duplicate sets the owner of the subtree", r.get("result") == "Main", r)
        check("undo duplicate", undo() and xo_json("eval", "EditorInterface.get_edited_scene_root()"
                                                         ".has_node('Player2')")["result"] == "false")
        expect_error("duplicate a missing node", ["node", "duplicate", "/Nope", "/X"],
                     "Could not resolve source node path: /Nope")
        r = xo_json("node", "rename", "/Player/Sprite", "Body")
        check("rename", r["path"] == "/Player/Body" and r["name"] == "Body", r)
        check("undo rename", undo() and xo_json("eval", "EditorInterface.get_edited_scene_root()"
                                                      ".has_node('Player/Sprite')")["result"] == "true")
        expect_error("rename to an empty name", ["node", "rename", "/Player", " "], "New node name may not be empty")
        r = xo_json("node", "move", "/Player/Sprite", "/Label")
        check("move to a new parent", r["path"] == "/Label/Sprite", r)
        r = xo_json("eval", "EditorInterface.get_edited_scene_root().get_node('Label/Sprite').owner.name")
        check("move keeps the owner", r.get("result") == "Main", r)
        check("undo move", undo() and xo_json("eval", "EditorInterface.get_edited_scene_root()"
                                                    ".has_node('Player/Sprite')")["result"] == "true")
        r = xo_json("node", "move", "/Player", "--index", "0")
        check("move to an index", xo_json("eval", "EditorInterface.get_edited_scene_root()"
                                                  ".get_child(0).name")["result"] == "Player", r)
        expect_error("move into a descendant", ["node", "move", "/Player", "/Player/Sprite"],
                     "Cannot move a node into itself or one of its descendants")
        expect_error("move the root", ["node", "move", "/", "--index", "0"], "Cannot move the scene root node")
        expect_error("move needs a path or --index", ["node", "move", "/Player"], "Provide NEW_PATH or --index",
                     code=64)
        r = xo_json("node", "delete", "/Player")
        check("delete", r == {"path": "/Player"}, r)
        check("undo delete", undo() and xo_json(
            "eval", "EditorInterface.get_edited_scene_root().get_node('Player/Sprite').owner.name")["result"] == "Main")
        expect_error("delete the root", ["node", "delete", "/"], "Cannot delete the scene root node")
        expect_error("delete a missing node", ["node", "delete", "/Nope"], "Could not resolve node path: /Nope")

        # transforms
        r = xo_json("node", "transform2d", "/Player", "--position", "10,20", "--rotation", "90", "--scale", "2,2")
        check("transform2d", r == {"path": "/Player", "name": "Player", "type": "CharacterBody2D"}, r)
        check("transform2d values", value_of("/Player", "position") == "(10.0, 20.0)"
              and value_of("/Player", "scale") == "(2.0, 2.0)", value_of("/Player", "position"))
        check("undo transform2d", undo() and value_of("/Player", "position") == "(0.0, 0.0)")
        expect_error("transform2d on a Control", ["node", "transform2d", "/Label", "--position", "1,2"],
                     "Node at /Label is not a Node2D")
        expect_error("transform2d needs a value", ["node", "transform2d", "/Player"],
                     "Provide at least one transform value", code=64)
        expect_error("transform2d bad position", ["node", "transform2d", "/Player", "--position", "zz"],
                     "Could not parse position value 'zz'")
        xo_json("node", "create", "/Cube", "--type", "Node3D")
        r = xo_json("node", "transform3d", "/Cube", "--position", "Vector3(1, 2, 3)", "--rotation", "0,90,0",
                    "--rotation-order", "xyz")
        check("transform3d", r["type"] == "Node3D", r)
        check("transform3d values", value_of("/Cube", "position") == "(1.0, 2.0, 3.0)"
              and value_of("/Cube", "rotation_order") == "0", value_of("/Cube", "rotation_order"))
        expect_error("transform3d with two rotations",
                     ["node", "transform3d", "/Cube", "--rotation", "1,2,3", "--rotation-radians", "1,2,3"],
                     "Provide only one of --rotation", code=64)
        expect_error("transform3d bad rotation order",
                     ["node", "transform3d", "/Cube", "--rotation", "1,2,3", "--rotation-order", "abc"],
                     "Unsupported rotation order 'abc'")

        # fit-shape
        xo_json("node", "create", "/Area", "--type", "Area2D")
        xo_json("node", "create", "/Area/Box", "--type", "ColorRect")
        xo_json("node", "property", "set", "/Area/Box", "size", "Vector2(40, 20)")
        xo_json("node", "create", "/Area/Shape", "--type", "CollisionShape2D")
        xo_json("node", "create", "/Area/Other", "--type", "Node")
        r = xo_json("node", "fit-shape", "/Area/Shape", "--padding", "1")
        check("fit-shape 2d", r["shape_type"] == "RectangleShape2D" and r["size"] == [42, 22]
              and r["position"] == [20, 10] and r["sources"] == ["/Area/Box"] and len(r["warnings"]) == 1, r)
        check("undo fit-shape", undo() and value_of("/Area/Shape", "shape") == "")
        xo_json("node", "create", "/Body3D", "--type", "StaticBody3D")
        xo_json("node", "create", "/Body3D/Mesh", "--type", "MeshInstance3D")
        xo_json("eval", "var m = BoxMesh.new()\nm.size = Vector3(2, 4, 6)\n"
                        "EditorInterface.get_edited_scene_root().get_node('Body3D/Mesh').mesh = m")
        xo_json("node", "create", "/Body3D/Shape", "--type", "CollisionShape3D")
        r = xo_json("node", "fit-shape", "/Body3D/Shape")
        check("fit-shape 3d", r["shape_type"] == "BoxShape3D" and r["size"] == [2, 4, 6] and r["position"] == [0, 0, 0],
              r)
        # S1 variant literal shorthands
        xo_json("node", "property", "set", "/Player", "position", "Vector2.ZERO")
        check("variant literal Vector2.ZERO", value_of("/Player", "position") == "(0.0, 0.0)")
        xo_json("node", "property", "set", "/Player", "position", "Vector2(.5, -.25)")
        check("variant literal leading dot", value_of("/Player", "position") == "(0.5, -0.25)")
        # S2 fit-shape cylinder & in-place resize (including in a saved scene, #12)
        r = xo_json("node", "fit-shape", "/Body3D/Shape", "--shape", "cylinder")
        check("fit-shape 3d cylinder", r["shape_type"] == "CylinderShape3D" and r.get("shape_created") is True
              and "height" in r.get("dimensions", {}), r)
        xo_json("scene", "save")
        xo_json("eval", "EditorInterface.get_edited_scene_root().get_node('Body3D/Shape').shape.margin = 0.25")
        r_reuse = xo_json("node", "fit-shape", "/Body3D/Shape", "--shape", "cylinder", "--padding", "0.5")
        check("fit-shape reuses built-in shape in saved scene",
              r_reuse.get("shape_created") is False
              and xo_json("eval", "EditorInterface.get_edited_scene_root().get_node('Body3D/Shape').shape.margin")["result"] == "0.25",
              r_reuse)
        # Built-in shape belonging to another instanced scene (Editable Children) must NOT be mutated in place (#12).
        xo_json("eval", (
            'var ps = PackedScene.new()\n'
            'var b = StaticBody3D.new(); b.name = "OtherBody"\n'
            'var m = MeshInstance3D.new(); m.name = "Mesh"; var bm = BoxMesh.new(); bm.size = Vector3(2, 2, 2); m.mesh = bm\n'
            'var cs = CollisionShape3D.new(); cs.name = "Shape"; cs.shape = BoxShape3D.new()\n'
            'b.add_child(m); m.owner = b; b.add_child(cs); cs.owner = b\n'
            'ps.pack(b)\n'
            'ResourceSaver.save(ps, "res://other_shape.tscn")\n'
            'var inst = load("res://other_shape.tscn").instantiate()\n'
            'inst.name = "OtherInst"\n'
            'var root = EditorInterface.get_edited_scene_root()\n'
            'root.add_child(inst); inst.owner = root\n'
            'root.set_editable_instance(inst, true)\n'
            'return true'
        ))
        r_inst = xo_json("node", "fit-shape", "/OtherInst/Shape", "--shape", "box")
        check("fit-shape creates new shape instead of mutating foreign scene built-in shape",
              r_inst.get("shape_created") is True, r_inst)
        # S2 generate-collision
        xo_json("node", "create", "/Prop3D", "--type", "MeshInstance3D")
        xo_json("eval", "var m = BoxMesh.new()\nm.size = Vector3(2, 2, 2)\n"
                        "EditorInterface.get_edited_scene_root().get_node('Prop3D').mesh = m")
        gc = xo_json("node", "generate-collision", "/Prop3D", "--body", "static", "--shape", "box")
        check("generate-collision box",
              gc["undoable"] is True
              and len(gc["colliders"]) == 1
              and gc["colliders"][0]["body_type"] == "StaticBody3D"
              and gc["colliders"][0]["shape_type"] == "BoxShape3D"
              and gc["colliders"][0]["status"] == "created", gc)
        gc_dup = xo_json("node", "generate-collision", "/Prop3D", "--body", "static", "--shape", "box")
        check("generate-collision updates existing generated collider",
              len(gc_dup["colliders"]) == 1 and gc_dup["colliders"][0]["status"] == "updated", gc_dup)
        gc_ref = xo_json("node", "generate-collision", "/Prop3D", "--refresh")
        check("generate-collision --refresh reuses stored body and shape",
              len(gc_ref["colliders"]) == 1
              and gc_ref["colliders"][0]["shape_type"] == "BoxShape3D"
              and gc_ref["colliders"][0]["status"] == "updated", gc_ref)
        check("undo generate-collision", undo())
        # Recursive generate-collision skips non-editable instanced meshes with a warning (#11).
        xo_json("node", "create", "/RecGroup", "--type", "Node3D")
        xo_json("node", "create", "/RecGroup/EditableMesh", "--type", "MeshInstance3D")
        xo_json("eval", "var m = BoxMesh.new()\nm.size = Vector3(1, 1, 1)\n"
                        "EditorInterface.get_edited_scene_root().get_node('RecGroup/EditableMesh').mesh = m")
        xo_json("eval", (
            'var ps = PackedScene.new()\n'
            'var r = Node3D.new(); r.name = "InstRoot"\n'
            'var mi = MeshInstance3D.new(); mi.name = "LockedMesh"; mi.mesh = BoxMesh.new()\n'
            'r.add_child(mi); mi.owner = r\n'
            'ps.pack(r)\n'
            'ResourceSaver.save(ps, "res://locked_mesh.tscn")\n'
            'var inst = load("res://locked_mesh.tscn").instantiate()\n'
            'inst.name = "Inst"\n'
            'var grp = EditorInterface.get_edited_scene_root().get_node("RecGroup")\n'
            'grp.add_child(inst); inst.owner = EditorInterface.get_edited_scene_root()\n'
            'return true'
        ))
        gc_rec = xo_json("node", "generate-collision", "/RecGroup", "--body", "static", "--shape", "box", "--recursive")
        check("generate-collision --recursive skips locked instance mesh with warning",
              len(gc_rec["colliders"]) == 1
              and gc_rec["colliders"][0]["mesh_path"] == "/RecGroup/EditableMesh"
              and any("LockedMesh" in w for w in gc_rec.get("warnings", [])), gc_rec)
        expect_error("fit-shape on a non-shape", ["node", "fit-shape", "/Player"],
                     "Node at /Player is not a CollisionShape2D or CollisionShape3D")

        # Moving/reparenting under a node with internal children (ScrollContainer
        # has internal scrollbars) must not count internal children in move_child.
        xo_json("node", "create", "/Scroll", "--type", "ScrollContainer")
        xo_json("node", "create", "/Scroll/First", "--type", "Control")
        xo_json("node", "create", "/Scroll/Second", "--type", "Control")
        xo_json("node", "create", "/Outside", "--type", "Control")
        xo_json("node", "move", "/Scroll/First", "/Scroll")
        sc_children = [c["name"] for c in xo_json("node", "children", "/Scroll")
                       if c["name"] in ("First", "Second", "Outside")]
        check("node move reorder under ScrollContainer ignores internal children",
              sc_children == ["Second", "First"], sc_children)
        xo_json("node", "move", "/Outside", "/Scroll")
        sc_children2 = [c["name"] for c in xo_json("node", "children", "/Scroll")
                        if c["name"] in ("First", "Second", "Outside")]
        check("node move reparent under ScrollContainer ignores internal children",
              sc_children2 == ["Second", "First", "Outside"], sc_children2)

        state = xo_json("editor", "state")
        check("scene is marked unsaved", state.get("current_scene_unsaved") is True, state)
    finish()


if __name__ == "__main__":
    main()
