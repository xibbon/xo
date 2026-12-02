#!/usr/bin/env python3
"""End-to-end test of the tileset verbs (xoCmdTileSet.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_tileset.py

The test makes its atlas PNG and its TileSet with `xo eval`, so the fixture
has no binary files.
"""

import json
import struct
import tempfile
import time
from pathlib import Path

from harness import Editor, check, expect_error, finish, xo, xo_json

RES = ["--resource", "res://tiles.tres"]

# A 64x32 atlas of 16x16 cells: (0,0) red, (1,0) green, (0,1) blue. The other
# cells are transparent.
SETUP = """var img = Image.create_empty(64, 32, false, Image.FORMAT_RGBA8)
img.fill_rect(Rect2i(0, 0, 16, 16), Color.RED)
img.fill_rect(Rect2i(16, 0, 16, 16), Color.GREEN)
img.fill_rect(Rect2i(0, 16, 16, 16), Color.BLUE)
img.save_png("res://atlas.png")
var fs = EditorInterface.get_resource_filesystem()
fs.update_file("res://atlas.png")
fs.reimport_files(PackedStringArray(["res://atlas.png"]))
var ts = TileSet.new()
ts.tile_size = Vector2i(16, 16)
var packed = PackedScene.new()
var n = Node2D.new()
n.name = "Prop"
packed.pack(n)
n.free()
ResourceSaver.save(packed, "res://prop.tscn")
return ResourceSaver.save(ts, "res://tiles.tres")"""


def ev(code):
    return xo_json("eval", code).get("result")


def info(*target):
    return xo_json("tileset", "info", *(target or RES))


def undo():
    return xo_json("editor", "undo")


def redo():
    return xo_json("editor", "redo")


def tiles(source=0, *extra):
    return [(t["coords"]["x"], t["coords"]["y"], t["alternative"])
            for t in xo_json("tileset", "tile", "list", *RES, str(source), *extra)]


def main():
    with Editor() as ed:
        check("setup", ev(SETUP) == "0")
        tres = ed.path("tiles.tres")
        log_file = ed.runtime / f"{ed.name}.log"
        # The first import of the PNG can log an image error, so only the
        # lines after the setup count.
        time.sleep(0.5)
        log_start = len(log_file.read_text().splitlines())

        # info and targets
        r = info()
        check("info", r == {"target": "res://tiles.tres", "tile_size": {"x": 16, "y": 16}, "source_count": 0,
                            "terrain_set_count": 0, "custom_data_layer_count": 0, "pattern_count": 0}, r)
        p = xo("--output", "table", "tileset", "info", *RES)
        check("info table", "tile_size\t16,16" in p.stdout and "pattern_count\t0" in p.stdout, p.stdout)
        expect_error("info needs a target", ["tileset", "info"], "Provide exactly one of --resource PATH or --node PATH",
                     code=64)
        expect_error("info with two targets", ["tileset", "info", *RES, "--node", "/X"],
                     "Provide exactly one of --resource PATH or --node PATH", code=64)
        expect_error("info of a missing file", ["tileset", "info", "--resource", "res://none.tres"],
                     "Could not load TileSet resource: res://none.tres")
        expect_error("info of a missing node", ["tileset", "info", "--node", "/Nope"],
                     "Could not resolve node path: /Nope")
        expect_error("info of a node without a TileSet", ["tileset", "info", "--node", "/Label"],
                     "Node does not expose a TileSet: /Label")

        # source add-atlas, list, get, set
        r = xo_json("tileset", "source", "add-atlas", *RES, "res://atlas.png")
        check("source add-atlas", r == {"target": "res://tiles.tres", "source": {
            "source_id": 0, "type": "atlas", "name": "", "texture_path": "res://atlas.png", "tile_count": 0}}, r)
        check("add-atlas saves the TileSet file", "TileSetAtlasSource" in tres.read_text())
        undo()
        check("undo add-atlas", info()["source_count"] == 0 and "TileSetAtlasSource" not in tres.read_text())
        redo()
        check("redo add-atlas", info()["source_count"] == 1 and "TileSetAtlasSource" in tres.read_text())
        expect_error("add-atlas with a used id", ["tileset", "source", "add-atlas", *RES, "res://atlas.png",
                                                  "--source-id", "0"], "TileSet source id already exists: 0")
        expect_error("add-atlas with a missing texture", ["tileset", "source", "add-atlas", *RES, "res://none.png"],
                     "Could not load Texture2D resource: res://none.png")
        expect_error("add-atlas with a bad region size", ["tileset", "source", "add-atlas", *RES, "res://atlas.png",
                                                          "--texture-region-size", "16"],
                     "--texture-region-size must use X,Y integer form", code=64)
        r = xo_json("tileset", "source", "add-scenes", *RES)
        check("source add-scenes", r["source"] == {"source_id": 1, "type": "scenes", "name": "", "scene_count": 0}, r)
        r = xo_json("tileset", "source", "add-atlas", *RES, "res://atlas.png", "--source-id", "5",
                    "--texture-region-size", "32,32")
        check("add-atlas with an id", r["source"]["source_id"] == 5, r)
        r = xo_json("tileset", "source", "list", *RES)
        check("source list", [(s["source_id"], s["type"]) for s in r] == [(0, "atlas"), (1, "scenes"), (5, "atlas")],
              r)
        p = xo("--output", "table", "tileset", "source", "list", *RES)
        check("source list table", p.stdout.splitlines()[0] ==
              "source_id\ttype\tname\ttexture_path\tscene_count\ttile_count", p.stdout)
        r = xo_json("tileset", "source", "get", *RES, "5", "texture_region_size", "margins")
        check("source get", r == [
            {"target": "res://tiles.tres", "source_id": 5, "property_name": "texture_region_size", "value": "(32, 32)"},
            {"target": "res://tiles.tres", "source_id": 5, "property_name": "margins", "value": "(0, 0)"}], r)
        r = xo_json("tileset", "source", "get", *RES, "0")
        check("source get all", any(x["property_name"] == "texture" for x in r) and
              not any(x["property_name"].startswith("_") for x in r), len(r))
        expect_error("source get of an unknown property", ["tileset", "source", "get", *RES, "0", "nope"],
                     "Unknown source property name(s): nope")
        expect_error("source get of a missing source", ["tileset", "source", "get", *RES, "9"],
                     "Could not resolve TileSet source id 9")
        r = xo_json("tileset", "source", "set", *RES, "5", "margins", "Vector2i(2, 0)")
        check("source set", r == {"target": "res://tiles.tres", "source_id": 5, "property_name": "margins",
                                  "value": "(2, 0)"}, r)
        undo()
        r = xo_json("tileset", "source", "get", *RES, "5", "margins")
        check("undo source set", r[0]["value"] == "(0, 0)", r)
        expect_error("source set of an unknown property", ["tileset", "source", "set", *RES, "5", "nope", "1"],
                     "Unknown source property name 'nope'")
        r = xo_json("tileset", "source", "remove", *RES, "5")
        check("source remove", r["source"]["source_id"] == 5 and info()["source_count"] == 2, r)
        undo()
        check("undo source remove", info()["source_count"] == 3)
        xo_json("tileset", "source", "remove", *RES, "5")

        # tiles
        r = xo_json("tileset", "tile", "auto-create", *RES, "0")
        check("tile auto-create", r == {"target": "res://tiles.tres", "source_id": 0, "created_count": 3,
                                        "removed_count": 0, "tile_count": 3}, r)
        check("tile list", tiles() == [(0, 0, 0), (0, 1, 0), (1, 0, 0)], tiles())
        undo()
        check("undo auto-create", tiles() == [])
        redo()
        r = xo_json("tileset", "tile", "auto-create", *RES, "0")
        check("auto-create again creates nothing", r["created_count"] == 0 and r["tile_count"] == 3, r)
        expect_error("auto-create on a scenes source", ["tileset", "tile", "auto-create", *RES, "1"],
                     "TileSet source 1 is not an atlas source")
        r = xo_json("tileset", "tile", "create", *RES, "0", "2,1")
        check("tile create", r == {"target": "res://tiles.tres", "tile": {
            "source_id": 0, "coords": {"x": 2, "y": 1}, "alternative": 0, "size": {"x": 1, "y": 1},
            "frame_count": 1}}, r)
        expect_error("tile create on a tile", ["tileset", "tile", "create", *RES, "0", "2,1"],
                     "Tile already exists at 2,1")
        expect_error("tile create outside the texture", ["tileset", "tile", "create", *RES, "0", "9,9"],
                     "Tile does not fit at 9,9")
        expect_error("tile create with bad coords", ["tileset", "tile", "create", *RES, "0", "a,b"],
                     "coords must use X,Y integer form", code=64)
        r = xo_json("tileset", "tile", "move", *RES, "0", "2,1", "3,1")
        check("tile move", r["tile"]["coords"] == {"x": 3, "y": 1} and (3, 1, 0) in tiles(), r)
        undo()
        check("undo tile move", (2, 1, 0) in tiles() and (3, 1, 0) not in tiles(), tiles())
        expect_error("tile move onto a tile", ["tileset", "tile", "move", *RES, "0", "2,1", "0,0"],
                     "Tile does not fit at 0,0")
        # Two animation frames of (2,1) need (3,1) and (4,1), and (4,1) is outside the texture.
        atlas = 'load("res://tiles.tres").get_source(0)'
        ev(f"{atlas}.set_tile_animation_frames_count(Vector2i(2, 1), 2)")
        expect_error("tile move checks the animation frames", ["tileset", "tile", "move", *RES, "0", "2,1", "3,1"],
                     "Tile does not fit at 3,1")
        ev(f"{atlas}.set_tile_animation_frames_count(Vector2i(2, 1), 1)")
        expect_error("tile coords out of range", ["tileset", "tile", "create", *RES, "0", "4294967296,0"],
                     "Tile coordinates out of range: 4294967296,0")

        # The undo of a removal puts back the TileData and the alternatives.
        xo_json("tileset", "tile", "set", *RES, "0", "2,1", "probability", "0.5")
        xo_json("tileset", "alternative", "create", *RES, "0", "2,1")
        xo_json("tileset", "tile", "set", *RES, "0", "2,1", "flip_v", "true", "--alternative", "1")

        def tile_data_kept(name):
            p = xo_json("tileset", "tile", "get", *RES, "0", "2,1", "probability")
            a = xo_json("tileset", "tile", "get", *RES, "0", "2,1", "flip_v", "--alternative", "1")
            check(name, p[0]["value"] == "0.5" and a[0]["value"] == "true", [p, a])

        r = xo_json("tileset", "tile", "auto-remove-transparent", *RES, "0")
        check("tile auto-remove-transparent", r["removed_count"] == 1 and r["tile_count"] == 3, r)
        undo()
        check("undo auto-remove-transparent", (2, 1, 0) in tiles())
        tile_data_kept("undo auto-remove-transparent keeps the tile data")
        r = xo_json("tileset", "tile", "remove", *RES, "0", "2,1")
        check("tile remove", r["tile"]["coords"] == {"x": 2, "y": 1} and (2, 1, 0) not in tiles(), r)
        undo()
        tile_data_kept("undo tile remove keeps the tile data")
        r = xo_json("tileset", "alternative", "remove", *RES, "0", "2,1", "1")
        undo()
        tile_data_kept("undo alternative remove keeps the alternative data")
        xo_json("tileset", "tile", "remove", *RES, "0", "2,1")
        expect_error("tile remove of a missing tile", ["tileset", "tile", "remove", *RES, "0", "2,1"],
                     "Could not resolve atlas tile at 2,1")
        # A bigger region leaves (0,1) outside the 2x1 grid.
        xo_json("tileset", "source", "set", *RES, "0", "texture_region_size", "Vector2i(32, 32)")
        r = xo_json("tileset", "tile", "cleanup-outside-texture", *RES, "0")
        check("tile cleanup-outside-texture", r["removed_count"] == 1 and r["tile_count"] == 2, r)
        undo()
        undo()
        check("undo cleanup and region size", tiles() == [(0, 0, 0), (0, 1, 0), (1, 0, 0)], tiles())

        # tile properties
        r = xo_json("tileset", "tile", "get", *RES, "0", "0,0", "probability")
        check("tile get", r == [{"target": "res://tiles.tres", "source_id": 0, "coords": {"x": 0, "y": 0},
                                 "alternative": 0, "property_name": "probability", "value": "1.0"}], r)
        r = xo_json("tileset", "tile", "set", *RES, "0", "0,0", "probability", "0.25")
        check("tile set", r == {"target": "res://tiles.tres", "source_id": 0, "coords": {"x": 0, "y": 0},
                                "alternative": 0, "property_name": "probability", "value": "0.25"}, r)
        check("tile set saves the file", "probability = 0.25" in tres.read_text())
        undo()
        r = xo_json("tileset", "tile", "get", *RES, "0", "0,0", "probability")
        check("undo tile set", r[0]["value"] == "1.0" and "probability" not in tres.read_text(), r)
        expect_error("tile set of an unknown property", ["tileset", "tile", "set", *RES, "0", "0,0", "nope", "1"],
                     "Unknown tile property name 'nope'")
        expect_error("tile get of a missing alternative", ["tileset", "tile", "get", *RES, "0", "0,0",
                                                           "--alternative", "4"], "Alternative id does not exist: 4")
        expect_error("tile set with a bad value", ["tileset", "tile", "set", *RES, "0", "0,0", "probability", "x("],
                     "Could not parse probability value 'x('")
        r = xo_json("tileset", "tile", "set-many", *RES, "0", "--tiles-json", '[[0,0],{"x":1,"y":0}]', "modulate",
                    "Color(1, 0, 0, 1)")
        check("tile set-many", r == {"target": "res://tiles.tres", "source_id": 0, "alternative": 0,
                                     "property_name": "modulate", "value": "(1.0, 0.0, 0.0, 1.0)",
                                     "changed_count": 2}, r)
        undo()
        r = xo_json("tileset", "tile", "get", *RES, "0", "1,0", "modulate")
        check("undo tile set-many", r[0]["value"] == "(1.0, 1.0, 1.0, 1.0)", r)
        expect_error("set-many with bad JSON", ["tileset", "tile", "set-many", *RES, "0", "--tiles-json", "[[0]]",
                                                "modulate", "Color(1, 0, 0, 1)"], "invalid coordinate JSON", code=64)
        expect_error("set-many with an empty list", ["tileset", "tile", "set-many", *RES, "0", "--tiles-json", "[]",
                                                     "modulate", "Color(1, 0, 0, 1)"],
                     "Provide at least one tile coordinate")

        # alternatives
        r = xo_json("tileset", "alternative", "create", *RES, "0", "0,0")
        check("alternative create", r["tile"] == {"source_id": 0, "coords": {"x": 0, "y": 0}, "alternative": 1}, r)
        check("tile list --alternatives", (0, 0, 1) in tiles(0, "--alternatives") and (0, 0, 1) not in tiles(),
              tiles(0, "--alternatives"))
        r = xo_json("tileset", "alternative", "rename", *RES, "0", "0,0", "1", "5")
        check("alternative rename", r["tile"]["alternative"] == 5 and (0, 0, 5) in tiles(0, "--alternatives"), r)
        undo()
        check("undo alternative rename", (0, 0, 1) in tiles(0, "--alternatives"))
        expect_error("alternative rename to the same id", ["tileset", "alternative", "rename", *RES, "0", "0,0", "1",
                                                            "1"],
                     "New alternative id must be different from the current alternative id")
        expect_error("alternative rename of a missing id", ["tileset", "alternative", "rename", *RES, "0", "0,0", "7",
                                                             "8"], "Alternative id does not exist: 7")
        r = xo_json("tileset", "tile", "set", *RES, "0", "0,0", "flip_h", "true", "--alternative", "1")
        check("tile set on an alternative", r["alternative"] == 1 and r["value"] == "true", r)
        r = xo_json("tileset", "alternative", "remove", *RES, "0", "0,0", "1")
        check("alternative remove", r["tile"]["alternative"] == 1 and (0, 0, 1) not in tiles(0, "--alternatives"), r)
        undo()
        check("undo alternative remove", (0, 0, 1) in tiles(0, "--alternatives"))
        expect_error("alternative remove of the base tile", ["tileset", "alternative", "remove", *RES, "0", "0,0",
                                                              "0"], "Alternative id must be greater than 0")

        # scene tiles
        r = xo_json("tileset", "scene", "add", *RES, "1", "res://prop.tscn")
        # A new scenes collection source gives the first scene tile the id 1.
        check("scene add", r == {"target": "res://tiles.tres", "scene": {
            "source_id": 1, "scene_id": 1, "scene_path": "res://prop.tscn", "display_placeholder": False}}, r)
        expect_error("scene add of a missing scene", ["tileset", "scene", "add", *RES, "1", "res://none.tscn"],
                     "Could not load PackedScene resource: res://none.tscn")
        expect_error("scene add with a used id", ["tileset", "scene", "add", *RES, "1", "res://prop.tscn", "--id",
                                                  "1"], "Scene tile id already exists: 1")
        expect_error("scene add to an atlas source", ["tileset", "scene", "add", *RES, "0", "res://prop.tscn"],
                     "TileSet source 0 is not a scenes collection source")
        r = xo_json("tileset", "scene", "set", *RES, "1", "1", "display_placeholder", "true")
        check("scene set display_placeholder", r["scene"]["display_placeholder"] is True, r)
        r = xo_json("tileset", "scene", "set", *RES, "1", "1", "id", "3")
        check("scene set id", r["scene"]["scene_id"] == 3, r)
        r = xo_json("tileset", "scene", "list", *RES, "1")
        check("scene list", r == [{"source_id": 1, "scene_id": 3, "scene_path": "res://prop.tscn",
                                   "display_placeholder": True}], r)
        undo()
        check("undo scene set id", xo_json("tileset", "scene", "list", *RES, "1")[0]["scene_id"] == 1)
        expect_error("scene set of an unknown property", ["tileset", "scene", "set", *RES, "1", "1", "color", "1"],
                     "Unsupported scene tile property: color")
        expect_error("scene set of a bad bool", ["tileset", "scene", "set", *RES, "1", "1", "display_placeholder",
                                                 "maybe"], "display_placeholder must be true or false")
        r = xo_json("tileset", "scene", "remove", *RES, "1", "1")
        check("scene remove", r["scene"]["scene_id"] == 1 and xo_json("tileset", "scene", "list", *RES, "1") == [], r)
        undo()
        r = xo_json("tileset", "scene", "list", *RES, "1")
        check("undo scene remove", r == [{"source_id": 1, "scene_id": 1, "scene_path": "res://prop.tscn",
                                          "display_placeholder": True}], r)
        expect_error("scene remove of a missing id", ["tileset", "scene", "remove", *RES, "1", "9"],
                     "Scene tile id does not exist: 9")

        # proxies
        r = xo_json("tileset", "proxy", "set-source", *RES, "7", "0")
        check("proxy set-source", r == {"target": "res://tiles.tres", "proxy": {
            "level": "source", "source_from": 7, "source_to": 0}}, r)
        r = xo_json("tileset", "proxy", "set-coords", *RES, "7", "1,1", "0", "0,0")
        check("proxy set-coords", r["proxy"] == {"level": "coords", "source_from": 7, "coords_from": {"x": 1, "y": 1},
                                                 "source_to": 0, "coords_to": {"x": 0, "y": 0}}, r)
        r = xo_json("tileset", "proxy", "set-alternative", *RES, "7", "1,1", "2", "0", "0,0", "1")
        check("proxy set-alternative", r["proxy"]["alternative_from"] == 2 and r["proxy"]["alternative_to"] == 1, r)
        r = xo_json("tileset", "proxy", "list", *RES)
        check("proxy list", [p["level"] for p in r] == ["source", "coords", "alternative"], r)
        r = xo_json("tileset", "proxy", "list", *RES, "--level", "coords")
        check("proxy list --level", len(r) == 1 and r[0]["level"] == "coords", r)
        p = xo("--output", "table", "tileset", "proxy", "list", *RES)
        check("proxy list table", "coords\t7\t1,1\t\t0\t0,0\t" in p.stdout, p.stdout)
        r = xo_json("tileset", "proxy", "map", *RES, "7", "1,1", "0")
        check("proxy map", r == {"target": "res://tiles.tres",
                                 "input": {"source_id": 7, "coords": {"x": 1, "y": 1}, "alternative": 0},
                                 "output": {"source_id": 0, "coords": {"x": 0, "y": 0}, "alternative": 0},
                                 "changed": True}, r)
        r = xo_json("tileset", "proxy", "set-source", *RES, "7", "1")
        undo()
        r = xo_json("tileset", "proxy", "list", *RES, "--level", "source")
        check("undo proxy set-source puts the old proxy back", r[0]["source_to"] == 0, r)
        r = xo_json("tileset", "proxy", "remove-coords", *RES, "7", "1,1")
        check("proxy remove-coords", r["proxy"]["level"] == "coords" and
              xo_json("tileset", "proxy", "list", *RES, "--level", "coords") == [], r)
        undo()
        check("undo proxy remove-coords", len(xo_json("tileset", "proxy", "list", *RES, "--level", "coords")) == 1)
        expect_error("proxy remove-source of a missing proxy", ["tileset", "proxy", "remove-source", *RES, "8"],
                     "Source-level TileSet proxy does not exist: 8")
        expect_error("proxy with -1,-1 coords", ["tileset", "proxy", "set-coords", *RES, "7", "-1,-1", "0", "0,0"],
                     "coords_from cannot be -1,-1")
        expect_error("proxy with a bad level", ["tileset", "proxy", "list", *RES, "--level", "tile"], "tile", code=64)
        r = xo_json("tileset", "proxy", "cleanup", *RES)
        check("proxy cleanup", r == {"target": "res://tiles.tres", "removed_count": 0, "remaining_count": 3}, r)
        r = xo_json("tileset", "proxy", "remove-alternative", *RES, "7", "1,1", "2")
        check("proxy remove-alternative", r["proxy"]["level"] == "alternative", r)
        r = xo_json("tileset", "proxy", "remove-source", *RES, "7")
        check("proxy remove-source", r["proxy"]["source_to"] == 0, r)
        r = xo_json("tileset", "proxy", "clear", *RES)
        check("proxy clear", r == {"target": "res://tiles.tres", "removed_count": 1, "remaining_count": 0}, r)
        undo()
        check("undo proxy clear", len(xo_json("tileset", "proxy", "list", *RES)) == 1)

        # merge and export-image
        xo_json("tileset", "source", "add-atlas", *RES, "res://atlas.png", "--source-id", "2")
        xo_json("tileset", "tile", "auto-create", *RES, "2")
        r = xo_json("tileset", "source", "merge", *RES, "0", "2", "--output-image", "res://merged.png")
        check("source merge", r == {"target": "res://tiles.tres", "source_id": 3, "output_image_path": "res://merged.png",
                                    "merged_source_count": 2, "deleted_originals": False}, r)
        check("merge writes the image", ed.path("merged.png").exists())
        r = xo_json("tileset", "source", "list", *RES)
        merged = [s for s in r if s["source_id"] == 3]
        check("merged source", merged and merged[0]["tile_count"] == 6 and
              merged[0]["texture_path"] == "res://merged.png", r)
        undo()
        check("undo merge", [s["source_id"] for s in xo_json("tileset", "source", "list", *RES)] == [0, 1, 2])
        r = xo_json("tileset", "source", "merge", *RES, "0", "2", "--output-image", "res://merged.png",
                    "--delete-originals")
        # get_next_source_id does not go back after an undo.
        check("merge --delete-originals", [s["source_id"] for s in xo_json("tileset", "source", "list", *RES)] ==
              [1, r["source_id"]] and r["source_id"] > 3, r)
        undo()
        check("undo merge --delete-originals",
              [s["source_id"] for s in xo_json("tileset", "source", "list", *RES)] == [0, 1, 2])
        expect_error("merge needs ids", ["tileset", "source", "merge", *RES, "--output-image", "res://m.png"],
                     "Provide at least one SOURCE_ID", code=64)
        expect_error("merge with the same id", ["tileset", "source", "merge", *RES, "0", "0", "--output-image",
                                                "res://m.png"], "Source ids must be unique")
        expect_error("merge of a scenes source", ["tileset", "source", "merge", *RES, "0", "1", "--output-image",
                                                  "res://m.png"], "TileSet source 1 is not an atlas source")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "atlas.png"
            r = xo_json("tileset", "source", "export-image", *RES, "0", str(out), "--max-size", "32")
            data = out.read_bytes() if out.exists() else b""
            size = struct.unpack(">II", data[16:24]) if len(data) > 24 else None
            check("source export-image", r["width"] == 32 and r["height"] == 16 and r["original_width"] == 64 and
                  r["texture_path"] == "res://atlas.png" and data[:8] == b"\x89PNG\r\n\x1a\n" and size == (32, 16), r)
            p = xo("--output", "table", "tileset", "source", "export-image", *RES, "0", str(out))
            check("export-image table", "size\t64x32" in p.stdout and "original_size\t64x32" in p.stdout, p.stdout)
        expect_error("export-image of a scenes source", ["tileset", "source", "export-image", *RES, "1", "x.png"],
                     "Source 1 is not an atlas source with a texture")

        # --node targets
        xo_json("node", "create", "/Ground", "--type", "TileMapLayer")
        xo_json("node", "property", "set", "/Ground", "tile_set", 'Resource("res://tiles.tres")')
        r = info("--node", "/Ground")
        check("info --node", r["target"] == "/Ground" and r["source_count"] == 3, r)
        xo_json("node", "create", "/Local", "--type", "TileMapLayer")
        check("built-in TileSet", ev('var l = EditorInterface.get_edited_scene_root().get_node("Local")\n'
                                     'l.tile_set = TileSet.new()\nreturn l.tile_set.get_path()') == "")
        r = xo_json("tileset", "source", "add-atlas", "--node", "/Local", "res://atlas.png")
        check("add-atlas --node", r["target"] == "/Local" and info("--node", "/Local")["source_count"] == 1, r)
        check("the scene is unsaved", xo_json("editor", "state").get("current_scene_unsaved") is not False)
        undo()
        check("undo add-atlas --node", info("--node", "/Local")["source_count"] == 0)

        # batch: a TileSet file step rolls back when a later step fails
        steps = [["tileset", "tile", "set", *RES, "0", "0,0", "probability", "0.5"],
                 ["tileset", "tile", "set", *RES, "0", "0,0", "nope", "1"]]
        p = xo("batch", "--json", json.dumps(steps), check=False)
        r = xo_json("tileset", "tile", "get", *RES, "0", "0,0", "probability")
        check("batch rolls back a tileset step", p.returncode == 31 and r[0]["value"] == "1.0" and
              "probability" not in tres.read_text(), p.stdout + p.stderr)

        lines = log_file.read_text().splitlines()[log_start:]
        errors = [line for line in lines if line.startswith("ERROR:")]
        check("no engine errors in the editor log", not errors, errors[:5])
    finish()


if __name__ == "__main__":
    main()
