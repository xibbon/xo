#!/usr/bin/env python3
"""End-to-end test of the tilemap verbs (xoCmdTileMap.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_tilemap.py

The test makes its atlas PNG, its TileSet (with a terrain) and its
TileMapLayer with `xo eval` and `xo node`, so the fixture has no binary files.
"""

import json
import time

from harness import Editor, check, expect_error, finish, xo, xo_json

L = "/Ground"

# A 64x32 atlas of 16x16 cells with six tiles. Tile (3,0) is the full "Grass"
# terrain tile of terrain set 0 (match sides).
SETUP = """var img = Image.create_empty(64, 32, false, Image.FORMAT_RGBA8)
img.fill(Color.WHITE)
img.save_png("res://atlas.png")
var fs = EditorInterface.get_resource_filesystem()
fs.update_file("res://atlas.png")
fs.reimport_files(PackedStringArray(["res://atlas.png"]))
var ts = TileSet.new()
ts.tile_size = Vector2i(16, 16)
var atlas = TileSetAtlasSource.new()
atlas.texture = load("res://atlas.png")
atlas.texture_region_size = Vector2i(16, 16)
for c in [Vector2i(0, 0), Vector2i(1, 0), Vector2i(2, 0), Vector2i(3, 0), Vector2i(0, 1), Vector2i(1, 1)]:
	atlas.create_tile(c)
ts.add_source(atlas, 0)
ts.add_terrain_set()
ts.set_terrain_set_mode(0, TileSet.TERRAIN_MODE_MATCH_SIDES)
ts.add_terrain(0)
ts.set_terrain_name(0, 0, "Grass")
var d = atlas.get_tile_data(Vector2i(3, 0), 0)
d.terrain_set = 0
d.terrain = 0
for bit in [TileSet.CELL_NEIGHBOR_RIGHT_SIDE, TileSet.CELL_NEIGHBOR_BOTTOM_SIDE, TileSet.CELL_NEIGHBOR_LEFT_SIDE, TileSet.CELL_NEIGHBOR_TOP_SIDE]:
	d.set_terrain_peering_bit(bit, 0)
return ResourceSaver.save(ts, "res://tiles.tres")"""


def ev(code):
    return xo_json("eval", code).get("result")


def undo():
    return xo_json("editor", "undo")


def redo():
    return xo_json("editor", "redo")


def cells(*extra):
    return {(c["cell"]["x"], c["cell"]["y"]): (c["source"], c["coords"]["x"], c["coords"]["y"], c["alternative"])
            for c in xo_json("tilemap", "cell", "list", L, *extra)}


def paint(x, y, ax=0, ay=0):
    return xo_json("tilemap", "cell", "set", L, f"{x},{y}", "--source", "0", "--coords", f"{ax},{ay}")


def clear_layer():
    ev('EditorInterface.get_edited_scene_root().get_node("Ground").clear()')


def main():
    with Editor() as ed:
        check("setup", ev(SETUP) == "0")
        log_file = ed.runtime / f"{ed.name}.log"
        time.sleep(0.5)
        log_start = len(log_file.read_text().splitlines())
        xo_json("node", "create", L, "--type", "TileMapLayer")
        xo_json("node", "property", "set", L, "tile_set", 'Resource("res://tiles.tres")')

        # cell get/set/erase/list
        r = xo_json("tilemap", "cell", "get", L, "0,0")
        check("cell get of an empty cell", r == {"layer_path": L, "cell": {"x": 0, "y": 0}, "source": -1,
                                                 "coords": {"x": -1, "y": -1}, "alternative": -1}, r)
        r = paint(2, 3, 1, 0)
        check("cell set", r == {"layer_path": L, "cell": {"x": 2, "y": 3}, "source": 0, "coords": {"x": 1, "y": 0},
                                "alternative": 0}, r)
        p = xo("--output", "table", "tilemap", "cell", "get", L, "2,3")
        check("cell get table", "cell\t2,3" in p.stdout and "coords\t1,0" in p.stdout, p.stdout)
        undo()
        check("undo cell set", cells() == {})
        redo()
        check("redo cell set", cells() == {(2, 3): (0, 1, 0, 0)})
        r = xo_json("tilemap", "cell", "erase", L, "2,3")
        check("cell erase", r["source"] == -1 and cells() == {}, r)
        undo()
        check("undo cell erase", cells() == {(2, 3): (0, 1, 0, 0)})
        for x, y in [(0, 0), (1, 0), (0, 1)]:
            paint(x, y)
        r = xo_json("tilemap", "cell", "list", L)
        check("cell list is sorted by row", [(c["cell"]["x"], c["cell"]["y"]) for c in r] ==
              [(0, 0), (1, 0), (0, 1), (2, 3)], r)
        check("cell list --rect", list(cells("--rect", "0,0,2,1")) == [(0, 0), (1, 0)])
        check("cell list --offset --limit", list(cells("--offset", "1", "--limit", "2")) == [(1, 0), (0, 1)])
        expect_error("cell list with a bad rect", ["tilemap", "cell", "list", L, "--rect", "1,2"],
                     "--rect must use X,Y,W,H integer form", code=64)
        expect_error("cell list with a negative offset", ["tilemap", "cell", "list", L, "--offset", "-1"],
                     "--offset must be 0 or greater", code=64)
        expect_error("cell get of a missing node", ["tilemap", "cell", "get", "/Nope", "0,0"],
                     "Could not resolve node path: /Nope")
        expect_error("cell get of a node that is not a layer", ["tilemap", "cell", "get", "/Label", "0,0"],
                     "Node is not a TileMapLayer: /Label")
        expect_error("cell get with bad coords", ["tilemap", "cell", "get", L, "0"],
                     "cell must use X,Y integer form", code=64)

        # draw
        clear_layer()
        r = xo_json("tilemap", "draw", "paint", L, "--at", "4,4", "--source", "0", "--coords", "2,0")
        check("draw paint", r["changed_count"] == 1 and cells() == {(4, 4): (0, 2, 0, 0)}, r)
        r = xo_json("tilemap", "draw", "paint", L, "--at", "4,4", "--source", "0", "--coords", "2,0")
        check("draw paint of the same tile changes nothing", r["changed_count"] == 0 and r["cells"] == [], r)
        r = xo_json("tilemap", "draw", "line", L, "--from", "0,0", "--to", "3,2", "--source", "0", "--coords", "0,0")
        check("draw line", r["changed_count"] == 4 and set(cells()) == {(0, 0), (1, 1), (2, 1), (3, 2), (4, 4)},
              r)
        undo()
        check("undo draw line", set(cells()) == {(4, 4)})
        r = xo_json("tilemap", "draw", "rect", L, "--from", "2,2", "--to", "0,0", "--source", "0", "--coords", "1,0")
        check("draw rect", r["changed_count"] == 9 and len(cells()) == 10, r)
        p = xo("--output", "table", "tilemap", "draw", "rect", L, "--from", "0,0", "--to", "0,0", "--erase")
        check("draw rect --erase", "changed_count\t1" in p.stdout and (0, 0) not in cells(), p.stdout)
        r = xo_json("tilemap", "draw", "bucket", L, "--at", "1,1", "--source", "0", "--coords", "0,1", "--contiguous")
        check("draw bucket --contiguous", r["changed_count"] == 8 and cells()[(4, 4)] == (0, 2, 0, 0), r)
        r = xo_json("tilemap", "draw", "bucket", L, "--at", "1,1", "--source", "0", "--coords", "2,0")
        check("draw bucket", r["changed_count"] == 8 and all(v == (0, 2, 0, 0) for v in cells().values()), r)
        undo()
        r = xo_json("tilemap", "draw", "bucket", L, "--at", "9,9", "--source", "0", "--coords", "1,1")
        check("draw bucket on an empty cell paints one cell", r["changed_count"] == 1, r)
        expect_error("draw needs --source", ["tilemap", "draw", "paint", L, "--at", "0,0", "--coords", "0,0"],
                     "--source is required unless --erase is used", code=64)
        expect_error("draw needs --coords", ["tilemap", "draw", "paint", L, "--at", "0,0", "--source", "0"],
                     "--coords is required unless --erase is used", code=64)
        expect_error("draw with a negative source", ["tilemap", "draw", "paint", L, "--at", "0,0", "--source", "-2",
                                                     "--coords", "0,0"], "TileMap draw source must be 0 or greater")

        # selection
        clear_layer()
        for x, y in [(0, 0), (1, 0), (0, 1)]:
            paint(x, y, x, 0)
        r = xo_json("tilemap", "selection", "get", L)
        check("selection get when empty", r == [], r)
        r = xo_json("tilemap", "selection", "pick", L, "--rect", "0,0,2,1")
        check("selection pick", r == {"layer_path": L, "coords": [{"x": 0, "y": 0}, {"x": 1, "y": 0}],
                                      "selected_count": 2}, r)
        r = xo_json("tilemap", "selection", "get", L)
        check("selection get", r == [{"layer_path": L, "coords": {"x": 0, "y": 0}},
                                     {"layer_path": L, "coords": {"x": 1, "y": 0}}], r)
        r = xo_json("tilemap", "selection", "get", L.lstrip("/"))
        check("one selection for /Ground and Ground", len(r) == 2 and r[0]["layer_path"] == "Ground", r)
        r = xo_json("tilemap", "selection", "set", L, "--coords-json", "[[0,1],[5,5]]")
        check("selection set", r["selected_count"] == 2, r)
        r = xo_json("tilemap", "selection", "move", L, "--delta", "2,0")
        check("selection move", r["moved_count"] == 1 and r["coords"] == [{"x": 2, "y": 1}, {"x": 7, "y": 5}], r)
        check("selection move moves the cells", (2, 1) in cells() and (0, 1) not in cells(), str(cells()))
        undo()
        check("undo selection move", (0, 1) in cells() and (2, 1) not in cells(), str(cells()))
        p = xo("--output", "table", "tilemap", "selection", "clear", L)
        check("selection clear", "selected_count\t0" in p.stdout, p.stdout)
        expect_error("selection move when empty", ["tilemap", "selection", "move", L, "--delta", "1,0"],
                     "TileMap command-side selection is empty for layer: /Ground")
        expect_error("selection set with bad JSON", ["tilemap", "selection", "set", L, "--coords-json", "{}"],
                     "invalid coordinate JSON", code=64)
        expect_error("selection pick with a negative size", ["tilemap", "selection", "pick", L, "--rect", "0,0,-1,1"],
                     "--rect width and height must be 0 or greater", code=64)

        # patterns (they change the TileSet file)
        tres = ed.path("tiles.tres")
        xo_json("tilemap", "selection", "pick", L, "--rect", "0,0,2,1")
        r = xo_json("tilemap", "pattern", "add-from-selection", L)
        check("pattern add-from-selection", r == {"layer_path": L, "pattern_index": 0, "used_cell_count": 2}, r)
        check("pattern is saved in the TileSet file", "TileMapPattern" in tres.read_text())
        r = xo_json("tilemap", "pattern", "list", L)
        check("pattern list", r == [{"layer_path": L, "pattern_index": 0, "used_cell_count": 2}], r)
        undo()
        check("undo pattern add", xo_json("tilemap", "pattern", "list", L) == [] and
              "TileMapPattern" not in tres.read_text())
        redo()
        r = xo_json("tilemap", "pattern", "paint", L, "0", "--at", "5,5")
        check("pattern paint", r["changed_count"] == 2 and r["used_cell_count"] == 2 and
              cells()[(5, 5)] == (0, 0, 0, 0) and cells()[(6, 5)] == (0, 1, 0, 0), r)
        undo()
        check("undo pattern paint", (5, 5) not in cells())
        r = xo_json("tilemap", "pattern", "transform", L, "0", "--transform", "rotate-90")
        check("pattern transform", r == {"layer_path": L, "pattern_index": 0, "used_cell_count": 2}, r)
        xo_json("tilemap", "pattern", "paint", L, "0", "--at", "5,5")
        # Rotate left: the cell at x=1 of a 2x1 pattern goes to (0,0), x=0 goes to (0,1).
        got = cells()
        check("transformed pattern paints a column", got.get((5, 5), (0,))[1:3] == (1, 0) and
              got.get((5, 6), (0,))[1:3] == (0, 0), str(got))
        check("rotate-90 changes the alternative flags", got.get((5, 5), (0, 0, 0, 0))[3] != 0, str(got))
        undo()
        undo()
        r = xo_json("tilemap", "pattern", "paint", L, "0", "--at", "5,5")
        check("undo pattern transform", r["cells"][0]["cell"] == {"x": 5, "y": 5} and
              cells()[(6, 5)] == (0, 1, 0, 0), r)
        undo()
        p = xo("--output", "table", "tilemap", "pattern", "remove", L, "0")
        check("pattern remove", "removed\ttrue" in p.stdout and xo_json("tilemap", "pattern", "list", L) == [],
              p.stdout)
        undo()
        check("undo pattern remove", len(xo_json("tilemap", "pattern", "list", L)) == 1)
        expect_error("pattern paint out of range", ["tilemap", "pattern", "paint", L, "3", "--at", "0,0"],
                     "TileSet pattern index is out of range: 3")
        expect_error("pattern remove with a negative index", ["tilemap", "pattern", "remove", L, "--", "-1"],
                     "pattern index must be 0 or greater", code=64)
        expect_error("pattern transform with a bad type", ["tilemap", "pattern", "transform", L, "0", "--transform",
                                                           "spin"], "spin", code=64)
        xo_json("tilemap", "selection", "clear", L)
        expect_error("pattern add without a selection", ["tilemap", "pattern", "add-from-selection", L],
                     "TileMap command-side selection is empty for layer: /Ground")

        # terrains
        r = xo_json("tilemap", "terrain", "list", L)
        check("terrain list", r == [{"layer_path": L, "terrain_set": 0, "terrain": 0, "name": "Grass",
                                     "mode": "sides"}], r)
        clear_layer()
        r = xo_json("tilemap", "terrain", "paint", L, "--at", "3,3", "--terrain-set", "0", "--terrain", "0")
        check("terrain paint", r["layer_path"] == L and r["terrain_set"] == 0 and r["terrain"] == 0 and
              r["changed_count"] >= 1 and cells().get((3, 3)) == (0, 3, 0, 0), r)
        undo()
        check("undo terrain paint", cells() == {})
        r = xo_json("tilemap", "terrain", "line", L, "--from", "0,0", "--to", "3,0", "--terrain-set", "0",
                    "--terrain", "0", "--type", "path")
        check("terrain line --type path", r["changed_count"] >= 4 and
              all(cells().get((x, 0)) == (0, 3, 0, 0) for x in range(4)), r)
        r = xo_json("tilemap", "terrain", "rect", L, "--from", "0,2", "--to", "1,3", "--terrain-set", "0",
                    "--terrain", "0")
        check("terrain rect", r["changed_count"] >= 4 and cells().get((1, 3)) == (0, 3, 0, 0), r)
        r = xo_json("tilemap", "terrain", "line", L, "--from", "0,0", "--to", "1,0", "--terrain-set", "0",
                    "--terrain", "0", "--erase")
        check("terrain line --erase", r["changed_count"] >= 2 and (0, 0) not in cells() and (1, 0) not in cells(),
              r)
        undo()
        check("undo terrain erase", (0, 0) in cells())
        # A bucket fill starts on terrain cells (the editor fills nothing
        # from a tile without a terrain) or on an empty cell in the used area.
        clear_layer()
        xo_json("tilemap", "terrain", "rect", L, "--from", "0,0", "--to", "2,2", "--terrain-set", "0", "--terrain", "0")
        p = xo("--output", "table", "tilemap", "terrain", "bucket", L, "--at", "1,1", "--terrain-set", "0",
               "--terrain", "0", "--contiguous", "--erase")
        check("terrain bucket --contiguous --erase", "changed_count\t9" in p.stdout and cells() == {}, p.stdout)
        undo()
        check("undo terrain bucket", len(cells()) == 9 and all(v == (0, 3, 0, 0) for v in cells().values()))
        clear_layer()
        paint(0, 0)
        paint(2, 2)
        r = xo_json("tilemap", "terrain", "bucket", L, "--at", "1,1", "--terrain-set", "0", "--terrain", "0")
        check("terrain bucket from an empty cell", r["changed_count"] == 7 and cells().get((1, 1)) == (0, 3, 0, 0) and
              cells().get((0, 0)) == (0, 0, 0, 0), r)
        undo()
        check("undo terrain bucket from an empty cell", set(cells()) == {(0, 0), (2, 2)})
        expect_error("terrain set out of range", ["tilemap", "terrain", "paint", L, "--at", "0,0", "--terrain-set",
                                                  "3", "--terrain", "0"], "TileSet terrain set is out of range: 3")
        expect_error("terrain out of range", ["tilemap", "terrain", "paint", L, "--at", "0,0", "--terrain-set", "0",
                                              "--terrain", "4"], "TileSet terrain is out of range: 4")
        expect_error("terrain needs --terrain", ["tilemap", "terrain", "paint", L, "--at", "0,0", "--terrain-set",
                                                 "0"], "--terrain", code=64)
        expect_error("terrain with a bad type", ["tilemap", "terrain", "paint", L, "--at", "0,0", "--terrain-set", "0",
                                                 "--terrain", "0", "--type", "blob"], "blob", code=64)
        xo_json("node", "create", "/Bare", "--type", "TileMapLayer")
        expect_error("terrain list without a TileSet", ["tilemap", "terrain", "list", "/Bare"],
                     "TileMapLayer has no TileSet assigned: /Bare")

        # batch: a tilemap step rolls back when a later step fails
        steps = [["tilemap", "cell", "set", L, "8,8", "--source", "0", "--coords", "1,1"],
                 ["tilemap", "cell", "set", "/Nope", "0,0", "--source", "0", "--coords", "0,0"]]
        p = xo("batch", "--json", json.dumps(steps), check=False)
        check("batch rolls back a tilemap step", p.returncode == 31 and (8, 8) not in cells(), p.stdout + p.stderr)

        # settings
        r = xo_json("tilemap", "settings", "get")
        check("settings get", r == {"grid": True, "highlight_selected": True}, r)
        r = xo_json("tilemap", "settings", "set", "--grid", "false")
        check("settings set", r == {"grid": False, "highlight_selected": True}, r)
        p = xo("--output", "table", "tilemap", "settings", "set", "--grid", "true", "--highlight-selected", "false")
        check("settings set table", p.stdout.splitlines() == ["grid\ttrue", "highlight_selected\tfalse"], p.stdout)
        xo_json("tilemap", "settings", "set", "--highlight-selected", "true")
        expect_error("settings set needs an option", ["tilemap", "settings", "set"],
                     "Provide at least one of --grid or --highlight-selected", code=64)
        expect_error("settings set with a bad bool", ["tilemap", "settings", "set", "--grid", "yes"],
                     "--grid must be true or false", code=64)

        # convert
        xo_json("node", "create", "/Old", "--type", "TileMap")
        check("setup TileMap", ev('var t = EditorInterface.get_edited_scene_root().get_node("Old")\n'
                                  't.tile_set = load("res://tiles.tres")\n'
                                  't.set_cell(0, Vector2i(1, 1), 0, Vector2i(2, 0))\n'
                                  't.add_layer(-1)\nt.set_layer_name(1, "Top")\n'
                                  't.set_cell(1, Vector2i(2, 2), 0, Vector2i(1, 0))\nreturn t.get_layers_count()') == "2")
        r = xo_json("tilemap", "convert", "/Old")
        check("convert", r["tile_map_path"] == "/Old" and r["converted_layer_count"] == 2 and
              len(r["layer_paths"]) == 2 and r["layer_paths"][1] == "/Old/Top", r)
        layer0 = r["layer_paths"][0]
        c = xo_json("tilemap", "cell", "get", layer0, "1,1")
        check("converted layer keeps its cells", c["coords"] == {"x": 2, "y": 0}, c)
        check("converted TileMap has no layers", ev('EditorInterface.get_edited_scene_root().get_node("Old")'
                                                    '.get_layers_count()') == "0")
        undo()
        check("undo convert", ev('var t = EditorInterface.get_edited_scene_root().get_node("Old")\n'
                                 'return [t.get_layers_count(), t.get_child_count(), '
                                 't.get_cell_atlas_coords(1, Vector2i(2, 2))]') == "[2, 0, (1, 0)]")
        expect_error("convert of a layer", ["tilemap", "convert", L], "Node is not a TileMap: /Ground")
        expect_error("convert of a missing node", ["tilemap", "convert", "/Nope"], "Could not resolve node path: /Nope")

        lines = log_file.read_text().splitlines()[log_start:]
        errors = [line for line in lines if line.startswith("ERROR:")]
        check("no engine errors in the editor log", not errors, errors[:5])
    finish()


if __name__ == "__main__":
    main()
