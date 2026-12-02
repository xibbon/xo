#!/usr/bin/env python3
"""End-to-end test of the spriteframes verbs (xoCmdSpriteFrames.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_spriteframes.py
"""

import json
import struct
import zlib

from harness import Editor, check, expect_error, finish, xo, xo_json

RES = "res://frames.tres"
R = ["--resource", RES]


def png(width, height):
    """An opaque RGB PNG of the given size."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    rows = b"".join(b"\x00" + b"\x80\x40\x20" * width for _ in range(height))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def undo(action):
    r = xo_json("editor", "undo")
    ok = r.get("count") == 1 and r.get("action_name") == action
    if not ok:
        print(f"       undo reply: {r}")
    return ok


def sf(*args, **kw):
    return xo_json("spriteframes", *args, **kw)


def names(target):
    return [a["name"] for a in sf("animation", "list", *target)]


def frames(animation, target=R):
    return sf("frame", "list", *target, animation)


def textures(animation, target=R):
    return [f.get("texture_path", f["texture_type"]) for f in frames(animation, target)]


def main():
    with Editor() as ed:
        ed.path("art").mkdir()
        ed.path("art/a.png").write_bytes(png(8, 8))
        ed.path("art/b.png").write_bytes(png(8, 8))
        ed.path("art/sheet.png").write_bytes(png(64, 32))  # 4 x 2 cells of 16 x 16
        xo_json("file", "scan", "--wait")
        r = xo_json("eval", 'ResourceLoader.exists("res://art/sheet.png", "Texture2D")')
        check("the test textures are imported", r.get("result") == "true", r)

        xo_json("node", "create", "/Hero", "--type", "AnimatedSprite2D")
        xo_json("node", "create", "/Hero3D", "--type", "AnimatedSprite3D")

        # ------------------------------------------------------------------
        # sprite get and the node errors
        r = sf("sprite", "get", "/Hero")
        check("sprite get without frames", r == {
            "node_path": "/Hero", "node_type": "AnimatedSprite2D", "animation": "default", "autoplay": "",
            "frame": 0, "frame_progress": 0.0, "speed_scale": 1.0, "playing": False, "playing_speed": 0.0}, r)
        expect_error("sprite get of another node type", ["spriteframes", "sprite", "get", "/Label"],
                     "Node is not an AnimatedSprite2D or AnimatedSprite3D: /Label")
        expect_error("sprite get of a missing node", ["spriteframes", "sprite", "get", "/Nope"],
                     "Could not resolve node path: /Nope")
        expect_error("info of a node without frames", ["spriteframes", "info", "--node", "/Hero"],
                     "AnimatedSprite node does not have a SpriteFrames resource assigned")

        # ------------------------------------------------------------------
        # assign
        r = sf("assign", "/Hero", "--new", "--save-as", RES)
        check("assign --new --save-as", r["resource_path"] == RES and r["node_type"] == "AnimatedSprite2D", r)
        check("assign --save-as writes the file", ed.path("frames.tres").exists())
        r = xo_json("eval", f'ResourceLoader.exists("{RES}")')
        check("the editor knows the new file", r.get("result") == "true", r)
        check("undo assign", undo("Assign SpriteFrames resource") and "resource_path" not in sf("sprite", "get", "/Hero"))
        r = sf("assign", "/Hero", "--resource", RES)
        check("assign --resource", r["resource_path"] == RES, r)
        r = sf("assign", "/Hero3D", "--new")
        check("assign --new without a file", r["node_type"] == "AnimatedSprite3D" and "resource_path" not in r, r)
        expect_error("assign needs one source", ["spriteframes", "assign", "/Hero", "--new", "--clear"],
                     "Provide exactly one of --resource PATH, --new, or --clear", code=64)
        expect_error("assign --save-as needs --new", ["spriteframes", "assign", "/Hero", "--clear", "--save-as", "x.tres"],
                     "--save-as can only be used with --new", code=64)
        expect_error("assign a missing resource", ["spriteframes", "assign", "/Hero", "--resource", "res://none.tres"],
                     "Could not load SpriteFrames resource: res://none.tres")
        expect_error("assign to another node type", ["spriteframes", "assign", "/Label", "--new"],
                     "Node is not an AnimatedSprite2D or AnimatedSprite3D: /Label")
        xo_json("node", "create", "/Tmp", "--type", "AnimatedSprite2D")
        sf("assign", "/Tmp", "--resource", RES)
        r = sf("assign", "/Tmp", "--clear")
        check("assign --clear", "resource_path" not in r, r)
        xo_json("node", "delete", "/Tmp")

        # ------------------------------------------------------------------
        # info and target errors
        r = sf("info", *R)
        check("info of a resource", r == {"target": RES, "target_kind": "resource", "resource_path": RES,
                                          "read_only": False, "animation_count": 1, "frame_count": 0}, r)
        r = sf("info", "--node", "/Hero")
        check("info of a node", r == {"target": "/Hero", "target_kind": "node", "resource_path": RES, "node_path": "/Hero",
                                      "read_only": False, "animation_count": 1, "frame_count": 0,
                                      "current_animation": "default", "autoplay": "", "playing": False,
                                      "playing_speed": 0.0}, r)
        r = sf("info", "--node", "/Hero3D")
        check("info of an AnimatedSprite3D", r["target_kind"] == "node" and "resource_path" not in r, r)
        expect_error("info needs a target", ["spriteframes", "info"],
                     "Provide exactly one of --resource PATH or --node PATH", code=64)
        expect_error("info takes one target", ["spriteframes", "info", *R, "--node", "/Hero"],
                     "Provide exactly one of --resource PATH or --node PATH", code=64)
        expect_error("info of a missing resource", ["spriteframes", "info", "--resource", "res://none.tres"],
                     "Could not load SpriteFrames resource: res://none.tres")
        expect_error("info of a file that is not SpriteFrames", ["spriteframes", "info", "--resource", "res://main.tscn"],
                     "Could not load SpriteFrames resource: res://main.tscn")
        p = xo("call", "spriteFramesInfo", '{"target": {}}', check=False)
        check("the server checks the target", p.returncode == 1 and
              "Provide exactly one SpriteFrames target: --resource PATH or --node PATH" in p.stderr, p.stderr)
        table = xo("--output", "table", "spriteframes", "info", *R).stdout.splitlines()
        check("info table fields", [l.split("\t")[0] for l in table] == [
            "target", "target_kind", "resource_path", "node_path", "read_only", "animation_count", "frame_count",
            "current_animation", "autoplay", "playing", "playing_speed"] and table[4] == "read_only\tfalse", table)

        # ------------------------------------------------------------------
        # animation create / get / set / list
        r = sf("animation", "create", *R, "run", "--fps", "10", "--loop", "false")
        check("animation create", r == {"target": RES, "name": "run", "fps": 10.0, "loop": False, "frame_count": 0,
                                        "autoplay": False, "current": False}, r)
        check("undo animation create", undo("Add SpriteFrames animation") and names(R) == ["default"])
        r = sf("animation", "create", *R, "run")
        check("animation create with defaults", r["fps"] == 5.0 and r["loop"] is True, r)
        expect_error("animation create of an existing name", ["spriteframes", "animation", "create", *R, "run"],
                     "SpriteFrames animation already exists: run")
        expect_error("animation name with a slash", ["spriteframes", "animation", "create", *R, "a/b"],
                     "Animation name may not contain '/'")
        expect_error("animation name with a comma", ["spriteframes", "animation", "create", *R, "a,b"],
                     "Animation name may not contain ','")
        expect_error("empty animation name", ["spriteframes", "animation", "create", *R, " "],
                     "Animation name may not be empty")
        expect_error("negative fps", ["spriteframes", "animation", "create", *R, "x", "--fps", "-1"],
                     "Animation FPS must be 0 or greater")
        r = sf("animation", "set", *R, "run", "--fps", "12", "--loop", "false")
        check("animation set", r["fps"] == 12.0 and r["loop"] is False, r)
        check("undo animation set", undo("Update SpriteFrames animation") and
              sf("animation", "get", *R, "run")["fps"] == 5.0)
        expect_error("animation set needs a value", ["spriteframes", "animation", "set", *R, "run"],
                     "Provide --fps, --loop, or both", code=64)
        expect_error("animation get of a missing name", ["spriteframes", "animation", "get", *R, "nope"],
                     "SpriteFrames animation does not exist: nope")
        r = sf("animation", "list", "--node", "/Hero")
        check("animation list of a node", [(a["name"], a["current"], a["target"]) for a in r] ==
              [("default", True, "/Hero"), ("run", False, "/Hero")], r)
        table = xo("--output", "table", "spriteframes", "animation", "list", *R).stdout.splitlines()
        check("animation list table", table[0] == "target\tname\tfps\tloop\tframe_count\tautoplay\tcurrent" and
              table[2] == f"{RES}\trun\t5.0\ttrue\t0\tfalse\tfalse", table)

        # ------------------------------------------------------------------
        # frame add / add-empty / add-sheet / list / get
        r = sf("frame", "add", *R, "run", "res://art/a.png", "art/b.png")
        check("frame add", r == {"target": RES, "animation": "run", "changed_count": 2, "animation_count": 2,
                                 "frame_count": 2}, r)
        r = frames("run")
        check("frame list", r[0] == {"target": RES, "animation": "run", "index": 0, "texture_path": "res://art/a.png",
                                     "texture_type": "CompressedTexture2D", "duration": 1.0, "is_atlas": False}
              and r[1]["texture_path"] == "res://art/b.png", r)
        expect_error("frame add of a missing texture", ["spriteframes", "frame", "add", *R, "run", "res://none.png"],
                     "Could not load Texture2D resource: res://none.png")
        expect_error("frame add past the end", ["spriteframes", "frame", "add", *R, "run", "res://art/a.png", "--at", "5"],
                     "Insert index 5 is outside 0...2")
        expect_error("frame add with a zero duration",
                     ["spriteframes", "frame", "add", *R, "run", "res://art/a.png", "--duration", "0"],
                     "Frame duration must be at least 0.01")
        expect_error("frame add needs a texture", ["spriteframes", "frame", "add", *R, "run"],
                     "Provide at least one texture path", code=64)
        expect_error("frame add to a missing animation", ["spriteframes", "frame", "add", *R, "nope", "res://art/a.png"],
                     "SpriteFrames animation does not exist: nope")

        r = sf("frame", "add-empty", *R, "run", "--at", "0", "--duration", "2")
        check("frame add-empty", r["changed_count"] == 1 and r["frame_count"] == 3, r)
        r = sf("frame", "get", *R, "run", "0")
        check("frame get of the empty frame", r["texture_type"] == "Texture2D" and r["duration"] == 2.0
              and "texture_path" not in r, r)
        check("undo frame add-empty", undo("Add empty SpriteFrames frame") and
              textures("run") == ["res://art/a.png", "res://art/b.png"])

        r = sf("frame", "add-sheet", *R, "run", "res://art/sheet.png", "--frame-size", "16,16")
        check("frame add-sheet", r["changed_count"] == 8 and r["frame_count"] == 10, r)
        r = sf("frame", "get", *R, "run", "3")
        check("frame get of a sheet frame", r["is_atlas"] is True and r["texture_type"] == "AtlasTexture"
              and r["atlas_path"] == "res://art/sheet.png" and r["region"] == {"x": 16, "y": 0, "width": 16, "height": 16}, r)
        table = xo("--output", "table", "spriteframes", "frame", "get", *R, "run", "3").stdout.splitlines()
        check("frame get table", table[-1] == "region\t16,0,16,16" and table[0] == f"target\t{RES}", table)
        check("undo frame add-sheet", undo("Add SpriteFrames from sheet") and len(frames("run")) == 2)
        sf("frame", "add-sheet", *R, "run", "res://art/sheet.png", "--frame-size", "16,16", "--order", "bt-rl",
           "--limit", "3", "--at", "0")
        r = [f["region"] for f in frames("run")[:3]]
        check("frame add-sheet order and limit", [(x["x"], x["y"]) for x in r] == [(48, 16), (48, 0), (32, 16)], r)
        undo("Add SpriteFrames from sheet")
        sf("frame", "add-sheet", *R, "run", "res://art/sheet.png", "--frame-size", "10,10", "--offset", "2,2",
           "--separation", "4,6", "--columns", "2", "--rows", "1")
        r = [f["region"] for f in frames("run")[2:]]
        check("frame add-sheet offset, separation and grid",
              r == [{"x": 2, "y": 2, "width": 10, "height": 10}, {"x": 16, "y": 2, "width": 10, "height": 10}], r)
        undo("Add SpriteFrames from sheet")
        sheet = ["spriteframes", "frame", "add-sheet", *R, "run", "res://art/sheet.png"]
        expect_error("add-sheet cell too large", [*sheet, "--frame-size", "80,16"], "Frame size does not fit inside texture")
        expect_error("add-sheet grid too large", [*sheet, "--frame-size", "16,16", "--columns", "5"],
                     "Requested sheet grid does not fit inside texture")
        expect_error("add-sheet zero size", [*sheet, "--frame-size", "0,16"], "Frame size must be greater than zero")
        expect_error("add-sheet limit 0", [*sheet, "--frame-size", "16,16", "--limit", "0"],
                     "Sprite sheet selection produced no frames")
        expect_error("add-sheet bad size", [*sheet, "--frame-size", "16"], "--frame-size must use X,Y integer form",
                     code=64)
        p = xo(*sheet, "--frame-size", "16,16", "--order", "zz", check=False)
        check("add-sheet bad order", p.returncode == 64, p.stderr)
        expect_error("frame get out of range", ["spriteframes", "frame", "get", *R, "run", "9"],
                     "Frame index 9 is outside 0..<2")

        # ------------------------------------------------------------------
        # frame set / duration / move / remove / copy
        r = sf("frame", "set", *R, "run", "0", "--texture", "res://art/b.png", "--duration", "2")
        check("frame set", r["texture_path"] == "res://art/b.png" and r["duration"] == 2.0 and r["index"] == 0, r)
        check("undo frame set", undo("Set SpriteFrames frame") and
              sf("frame", "get", *R, "run", "0")["texture_path"] == "res://art/a.png")
        expect_error("frame set needs a value", ["spriteframes", "frame", "set", *R, "run", "0"],
                     "Provide --texture, --duration, or both", code=64)
        r = sf("frame", "duration", *R, "run", "0", "1", "1", "--duration", "3")
        check("frame duration", r["changed_count"] == 2 and [f["duration"] for f in frames("run")] == [3.0, 3.0], r)
        check("undo frame duration", undo("Set SpriteFrames frame duration") and
              [f["duration"] for f in frames("run")] == [1.0, 1.0])
        expect_error("frame duration of a missing index", ["spriteframes", "frame", "duration", *R, "run", "7",
                                                           "--duration", "2"], "Frame index 7 is outside 0..<2")

        sf("frame", "add", *R, "run", "res://art/sheet.png")  # a, b, sheet
        r = sf("frame", "move", *R, "run", "0", "3")
        check("frame move to the end", r["changed_count"] == 1 and
              textures("run") == ["res://art/b.png", "res://art/sheet.png", "res://art/a.png"], r)
        check("undo frame move", undo("Move SpriteFrames frame") and
              textures("run") == ["res://art/a.png", "res://art/b.png", "res://art/sheet.png"])
        sf("frame", "move", *R, "run", "2", "0")
        check("frame move to the start", textures("run") == ["res://art/sheet.png", "res://art/a.png", "res://art/b.png"])
        undo("Move SpriteFrames frame")
        r = sf("frame", "move", *R, "run", "1", "1")
        check("frame move to the same index", r["changed_count"] == 0, r)
        expect_error("frame move out of range", ["spriteframes", "frame", "move", *R, "run", "0", "4"],
                     "Insert index 4 is outside 0...3")

        r = sf("frame", "remove", *R, "run", "0", "2")
        check("frame remove", r["changed_count"] == 2 and textures("run") == ["res://art/b.png"], r)
        check("undo frame remove", undo("Remove SpriteFrames frame") and
              textures("run") == ["res://art/a.png", "res://art/b.png", "res://art/sheet.png"])
        expect_error("frame remove needs an index", ["spriteframes", "frame", "remove", *R, "run"],
                     "Provide at least one frame index", code=64)

        r = sf("frame", "copy", *R, "run", "2", "0", "--to-animation", "default")
        check("frame copy", r["animation"] == "default" and r["changed_count"] == 2 and
              textures("default") == ["res://art/a.png", "res://art/sheet.png"], r)
        check("undo frame copy", undo("Copy SpriteFrames frame") and textures("default") == [])
        expect_error("frame copy to a missing animation",
                     ["spriteframes", "frame", "copy", *R, "run", "0", "--to-animation", "nope"],
                     "SpriteFrames animation does not exist: nope")

        # ------------------------------------------------------------------
        # animation duplicate / rename / clear / remove / clear-all
        r = sf("animation", "duplicate", *R, "run", "walk")
        check("animation duplicate", r["name"] == "walk" and r["frame_count"] == 3 and
              textures("walk") == textures("run"), r)
        check("undo animation duplicate", undo("Duplicate SpriteFrames animation") and "walk" not in names(R))
        sf("animation", "duplicate", *R, "run", "walk")

        r = sf("sprite", "set", "/Hero", "--animation", "walk", "--autoplay", "walk")
        check("sprite set animation and autoplay", r["animation"] == "walk" and r["autoplay"] == "walk", r)
        r = sf("animation", "rename", "--node", "/Hero", "walk", "stroll")
        check("animation rename", r == {"target": "/Hero", "name": "stroll", "fps": 5.0, "loop": True, "frame_count": 3,
                                        "autoplay": True, "current": True}, r)
        r = sf("sprite", "get", "/Hero")
        check("animation rename updates the node", r["animation"] == "stroll" and r["autoplay"] == "stroll", r)
        check("undo animation rename", undo("Rename SpriteFrames animation") and "walk" in names(R))
        r = sf("sprite", "get", "/Hero")
        check("undo animation rename restores the node", r["animation"] == "walk" and r["autoplay"] == "walk", r)

        r = sf("animation", "clear", *R, "walk")
        check("animation clear", r["changed_count"] == 3 and r["frame_count"] == 0 and "walk" in names(R), r)
        check("undo animation clear", undo("Clear SpriteFrames animation") and textures("walk") == textures("run"))

        r = sf("animation", "remove", *R, "walk")
        check("animation remove", r == {"target": RES, "animation": "walk", "changed_count": 1, "animation_count": 2,
                                        "frame_count": 3}, r)
        r = sf("sprite", "get", "/Hero")
        # As in the Godot SpriteFrames editor: the node shows the first animation
        # that is left (alphabetical order), and autoplay is cleared.
        left = sorted(names(R))
        check("animation remove moves the node to the next animation", r["animation"] == left[0]
              and r["autoplay"] == "", (r, left))
        check("undo animation remove", undo("Remove SpriteFrames animation") and
              textures("walk") == textures("run") and sf("animation", "get", *R, "walk")["fps"] == 5.0)
        r = sf("sprite", "get", "/Hero")
        check("undo animation remove restores the node", r["animation"] == "walk" and r["autoplay"] == "walk", r)

        r = sf("animation", "clear-all", *R)
        check("animation clear-all", r["changed_count"] == 3 and r["animation_count"] == 1 and "animation" not in r
              and names(R) == ["default"], r)
        r = sf("sprite", "get", "/Hero")
        check("clear-all resets the node", r["animation"] == "default" and r["autoplay"] == "", r)
        check("undo animation clear-all", undo("Clear all SpriteFrames animations") and
              names(R) == ["default", "run", "walk"] and len(frames("walk")) == 3)
        r = sf("sprite", "get", "/Hero")
        check("undo clear-all restores the node", r["animation"] == "walk" and r["autoplay"] == "walk", r)

        # ------------------------------------------------------------------
        # sprite set / play / pause / stop
        r = sf("sprite", "set", "/Hero", "--frame", "2", "--speed-scale", "2")
        check("sprite set frame and speed", r["frame"] == 2 and r["speed_scale"] == 2.0, r)
        check("undo sprite set", undo("Set AnimatedSprite state") and sf("sprite", "get", "/Hero")["speed_scale"] == 1.0)
        r = sf("sprite", "set", "/Hero", "--clear-autoplay")
        check("sprite set --clear-autoplay", r["autoplay"] == "", r)
        expect_error("sprite set of a missing animation", ["spriteframes", "sprite", "set", "/Hero", "--animation", "nope"],
                     "SpriteFrames animation does not exist: nope")
        expect_error("sprite set bad frame progress",
                     ["spriteframes", "sprite", "set", "/Hero", "--frame-progress", "2"],
                     "Frame progress must be between 0 and 1")
        expect_error("sprite set negative frame", ["spriteframes", "sprite", "set", "/Hero", "--frame", "-1"],
                     "Frame index must be 0 or greater")
        expect_error("sprite set needs a value", ["spriteframes", "sprite", "set", "/Hero"],
                     "Provide at least one value to set", code=64)
        expect_error("sprite set autoplay conflict",
                     ["spriteframes", "sprite", "set", "/Hero", "--autoplay", "run", "--clear-autoplay"],
                     "Use either --autoplay NAME or --clear-autoplay", code=64)
        p = xo("call", "animatedSpriteSet", '{"node_path": "/Hero"}', check=False)
        check("the server checks sprite set", p.returncode == 1 and
              "Provide at least one sprite property to set" in p.stderr, p.stderr)

        r = sf("sprite", "play", "/Hero", "run", "--custom-speed", "2")
        check("sprite play", r["playing"] is True and r["animation"] == "run" and r["playing_speed"] == 2.0, r)
        r = sf("sprite", "pause", "/Hero")
        check("sprite pause", r["playing"] is False and r["animation"] == "run", r)
        r = sf("sprite", "play", "/Hero")
        check("sprite play continues", r["playing"] is True and r["animation"] == "run", r)
        r = sf("sprite", "play-backwards", "/Hero")
        check("sprite play-backwards", r["playing"] is True and r["playing_speed"] < 0, r)
        r = sf("sprite", "stop", "/Hero")
        check("sprite stop", r["playing"] is False and r["frame"] == 0 and r["playing_speed"] == 0.0, r)
        # Godot uses --from-end when the animation changes (or for backward play).
        r = sf("sprite", "play", "/Hero", "walk", "--from-end")
        check("sprite play --from-end", r["playing"] is True and r["animation"] == "walk" and r["frame"] == 2, r)
        sf("sprite", "stop", "/Hero")
        # A raw client that leaves out custom_speed gets the default of 1.
        r = json.loads(xo("call", "animatedSpritePlay", '{"node_path": "/Hero", "animation": "run"}').stdout)
        check("sprite play without custom_speed", r["playing"] is True and r["playing_speed"] == 1.0, r)
        sf("sprite", "stop", "/Hero")
        expect_error("sprite play of a missing animation", ["spriteframes", "sprite", "play", "/Hero", "nope"],
                     "SpriteFrames animation does not exist: nope")
        table = xo("--output", "table", "spriteframes", "sprite", "get", "/Hero").stdout.splitlines()
        check("sprite table fields", [l.split("\t")[0] for l in table] == [
            "node_path", "node_type", "resource_path", "animation", "autoplay", "frame", "frame_progress",
            "speed_scale", "playing", "playing_speed"], table)

        # ------------------------------------------------------------------
        # A built-in SpriteFrames (AnimatedSprite3D) and undo in the scene history
        r = sf("animation", "create", "--node", "/Hero3D", "fly")
        check("animation create on a built-in SpriteFrames", r["target"] == "/Hero3D" and r["name"] == "fly", r)
        sf("frame", "add", "--node", "/Hero3D", "fly", "res://art/a.png")
        check("frame add on a built-in SpriteFrames", len(frames("fly", ["--node", "/Hero3D"])) == 1)
        check("undo on a built-in SpriteFrames", undo("Add SpriteFrames frame") and frames("fly", ["--node", "/Hero3D"]) == [])
        # A raw client that leaves out the frame duration gets the default of 1.
        target = {"node_path": "/Hero3D"}
        for method, extra, action in [("spriteFramesFrameAdd", {"texture_paths": ["res://art/a.png"]},
                                       "Add SpriteFrames frame"),
                                      ("spriteFramesFrameAddEmpty", {}, "Add empty SpriteFrames frame")]:
            p = xo("call", method, json.dumps({"target": target, "animation": "fly", **extra}), check=False)
            check(f"{method} without a duration", p.returncode == 0 and
                  [f["duration"] for f in frames("fly", ["--node", "/Hero3D"])][-1:] == [1.0], p.stdout + p.stderr)
            undo(action)

        # ------------------------------------------------------------------
        # batch rolls back SpriteFrames changes
        steps = [["spriteframes", "animation", "create", *R, "jump"],
                 ["spriteframes", "frame", "add", *R, "jump", "res://art/a.png"],
                 ["spriteframes", "frame", "get", *R, "jump", "5"]]
        p = xo("batch", "--json", json.dumps(steps), check=False)
        out = json.loads(p.stdout) if p.stdout.strip().startswith("{") else {}
        check("batch rolls back SpriteFrames changes", p.returncode == 31 and out.get("rolled_back") is True
              and "jump" not in names(R), p.stdout + p.stderr)

        # ------------------------------------------------------------------
        # The editor saves the edited .tres file with the scene.
        before = ed.path("frames.tres").read_text()
        check("changes stay in the editor before a save", "walk" not in before, before)
        xo_json("scene", "save")
        after = ed.path("frames.tres").read_text()
        check("scene save writes the edited SpriteFrames", '&"walk"' in after and '&"run"' in after, after)

        log = (ed.runtime / f"{ed.name}.log").read_text()
        errors = [l for l in log.splitlines() if l.startswith("ERROR:")]
        check("the verbs log no engine errors", not errors, errors)
    finish()


main()
