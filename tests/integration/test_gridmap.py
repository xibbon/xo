#!/usr/bin/env python3
"""End-to-end test of the gridmap verbs (xoCmdGridMap.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_gridmap.py
"""

from harness import Editor, check, expect_error, finish, xo, xo_json

# A MeshLibrary with item 0 "Floor" (a mesh and one shape) and item 3 "Wall"
# (a mesh and a navigation mesh). The test makes it, so no binary file is in
# the repository.
MAKE_LIBRARY = """var lib = MeshLibrary.new()
lib.create_item(0)
lib.set_item_name(0, "Floor")
lib.set_item_mesh(0, BoxMesh.new())
lib.set_item_shapes(0, [BoxShape3D.new(), Transform3D()])
lib.create_item(3)
lib.set_item_name(3, "Wall")
lib.set_item_mesh(3, BoxMesh.new())
lib.set_item_navigation_mesh(3, NavigationMesh.new())
return ResourceSaver.save(lib, "res://lib.tres")"""

SET_LIBRARY = """var grid = EditorInterface.get_edited_scene_root().get_node("Grid")
grid.mesh_library = load("res://lib.tres")
return grid.mesh_library != null"""


def cell(at):
    return xo_json("gridmap", "cell", "get", "/Grid", "--at", at)


def used_count():
    return len(xo_json("gridmap", "used", "/Grid")["cells"])


def main():
    with Editor():
        check("make a MeshLibrary", xo_json("eval", MAKE_LIBRARY).get("result") == "0")
        xo_json("node", "create", "/Grid", "--type", "GridMap")
        check("set the MeshLibrary", xo_json("eval", SET_LIBRARY).get("result") == "true")

        # library
        r = xo_json("gridmap", "library", "/Grid")
        # A sub-resource mesh has the path "res://lib.tres::BoxMesh_<id>".
        meshes = [i.pop("mesh", "") for i in r["items"]]
        check("library", r == {"grid_map_path": "/Grid", "library_path": "res://lib.tres", "cell_size": [2, 2, 2],
                               "items": [{"id": 0, "name": "Floor", "shape_count": 1, "has_navigation_mesh": False},
                                         {"id": 3, "name": "Wall", "shape_count": 0, "has_navigation_mesh": True}]}
              and all(m.startswith("res://lib.tres::BoxMesh") for m in meshes), r)
        t = xo("--output", "table", "gridmap", "library", "/Grid").stdout
        check("library table", t.startswith("id\tname\tmesh\tshape_count\thas_navigation_mesh\n")
              and "\tWall\tres://lib.tres::BoxMesh" in t and t.endswith("\t0\ttrue\n"), t)

        # cell get/set/erase
        r = cell("1,0,-2")
        check("cell get of an empty cell", r == {"x": 1, "y": 0, "z": -2, "item": -1, "orientation": 0}, r)
        r = xo_json("gridmap", "cell", "set", "/Grid", "--at", "1,0,-2", "--item", "Floor", "--orientation", "10")
        check("cell set by name", r == {"x": 1, "y": 0, "z": -2, "item": 0, "item_name": "Floor",
                                        "orientation": 10}, r)
        r = xo_json("gridmap", "cell", "set", "/Grid", "--at", "-1,-1,-1", "--item", "3")
        check("cell set by id", r["item"] == 3 and r["item_name"] == "Wall" and r["orientation"] == 0, r)
        xo_json("editor", "undo")
        check("undo cell set", cell("-1,-1,-1")["item"] == -1 and cell("1,0,-2")["item"] == 0)
        r = xo_json("gridmap", "cell", "erase", "/Grid", "--at", "1,0,-2")
        check("cell erase", r["item"] == -1, r)
        xo_json("editor", "undo")
        check("undo cell erase", cell("1,0,-2")["orientation"] == 10)
        t = xo("--output", "table", "gridmap", "cell", "get", "/Grid", "--at", "1,0,-2").stdout
        check("cell table", t == "x\t1\ny\t0\nz\t-2\nitem\t0\nitem_name\tFloor\norientation\t10\n", t)
        expect_error("cell set with a missing item id", ["gridmap", "cell", "set", "/Grid", "--at", "0,0,0",
                                                         "--item", "5"], "The MeshLibrary has no item 5")
        expect_error("cell set with a missing item name", ["gridmap", "cell", "set", "/Grid", "--at", "0,0,0",
                                                           "--item", "Roof"], "The MeshLibrary has no item named 'Roof'")
        expect_error("cell set with a bad orientation", ["gridmap", "cell", "set", "/Grid", "--at", "0,0,0",
                                                         "--item", "0", "--orientation", "24"],
                     "Orientation must be between 0 and 23")
        expect_error("cell with a bad coordinate", ["gridmap", "cell", "get", "/Grid", "--at", "1,2"],
                     "--at takes 3 numbers", code=64)
        expect_error("cell with a fraction", ["gridmap", "cell", "get", "/Grid", "--at", "1,2,0.5"],
                     "--at takes integer coordinates", code=64)
        expect_error("cell of a node that is not a GridMap", ["gridmap", "cell", "get", "/Label", "--at", "0,0,0"],
                     "Node at '/Label' is not a GridMap")
        expect_error("cell of a missing node", ["gridmap", "cell", "get", "/Nope", "--at", "0,0,0"],
                     "Could not resolve GridMap path: /Nope")

        # fill
        r = xo_json("gridmap", "fill", "/Grid", "--from", "0,0,0", "--to", "2,0,-1", "--item", "Wall")
        check("fill", r == {"grid_map_path": "/Grid", "changed": 6, "cells": [], "truncated": False}, r)
        r = xo_json("gridmap", "fill", "/Grid", "--from", "0,0,0", "--to", "2,0,-1", "--item", "Wall")
        check("fill again changes nothing", r["changed"] == 0, r)
        t = xo("--output", "table", "gridmap", "fill", "/Grid", "--from", "0,0,0", "--to", "0,0,0").stdout
        check("fill erase table", t == "grid_map_path\t/Grid\nchanged\t1\ncells\t0\ntruncated\tfalse\n", t)
        xo_json("editor", "undo")
        check("undo fill erase", cell("0,0,0")["item"] == 3)
        expect_error("fill of a large region", ["gridmap", "fill", "/Grid", "--from", "0,0,0", "--to", "100,100,100",
                                                "--item", "0"], "The region exceeds the 20000-cell limit")

        # used
        r = xo_json("gridmap", "used", "/Grid")
        check("used", r["changed"] == 0 and not r["truncated"] and len(r["cells"]) == 7
              and r["cells"][0] == {"x": 1, "y": 0, "z": -2, "item": 0, "item_name": "Floor", "orientation": 10}
              and r["cells"][1] == {"x": 0, "y": 0, "z": -1, "item": 3, "item_name": "Wall", "orientation": 0}, r)
        r = xo_json("gridmap", "used", "/Grid", "--item", "Floor")
        check("used --item", [(c["x"], c["z"]) for c in r["cells"]] == [(1, -2)], r)
        r = xo_json("gridmap", "used", "/Grid", "--limit", "2")
        check("used --limit", len(r["cells"]) == 2 and r["truncated"], r)
        t = xo("--output", "table", "gridmap", "used", "/Grid", "--item", "0").stdout
        check("used table", t == "x\ty\tz\titem\titem_name\torientation\n1\t0\t-2\t0\tFloor\t10\n", t)

        # orient
        r = xo_json("gridmap", "orient", "/Grid", "--at", "0,0,0", "--to", "2,0,-1", "--orientation", "16")
        check("orient a region", r["changed"] == 6 and cell("2,0,-1")["orientation"] == 16, r)
        r = xo_json("gridmap", "orient", "/Grid", "--at", "0,0,0", "--basis", "Basis(1, 0, 0, 0, 1, 0, 0, 0, 1)")
        check("orient by basis", r["changed"] == 1 and cell("0,0,0")["orientation"] == 0, r)
        xo_json("editor", "undo")
        check("undo orient", cell("0,0,0")["orientation"] == 16)
        r = xo_json("gridmap", "orient", "/Grid", "--at", "5,5,5", "--orientation", "1")
        check("orient an empty cell changes nothing", r["changed"] == 0, r)
        expect_error("orient needs one of --orientation or --basis", ["gridmap", "orient", "/Grid", "--at", "0,0,0"],
                     "Pass exactly one of --orientation or --basis.", code=64)
        expect_error("orient with a bad basis", ["gridmap", "orient", "/Grid", "--at", "0,0,0", "--basis", "nope"],
                     "Could not parse basis 'nope'")

        # clear
        r = xo_json("gridmap", "clear", "/Grid")
        check("clear", r["changed"] == 7 and used_count() == 0, r)
        xo_json("editor", "undo")
        check("one undo restores every cell", used_count() == 7)

        # batch rollback
        p = xo("batch", "--json", '[["gridmap", "clear", "/Grid"], ["gridmap", "cell", "set", "/Nope", "--at", '
                                  '"0,0,0", "--item", "0"]]', check=False)
        check("batch rolls back a gridmap step", p.returncode == 31 and used_count() == 7, p.stdout + p.stderr)
    finish()


if __name__ == "__main__":
    main()
