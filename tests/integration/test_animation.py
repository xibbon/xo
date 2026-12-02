#!/usr/bin/env python3
"""End-to-end test of the animation verbs (xoCmdAnimation.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_animation.py
"""

import json
import time

from harness import Editor, check, expect_error, finish, xo, xo_json

PLAYER = 'EditorInterface.get_edited_scene_root().get_node("Anim")'


def ev(code):
    return xo_json("eval", code).get("result")


def undo(name):
    r = xo_json("editor", "undo")
    return r.get("count") == 1 and r.get("action_name") == name, r


def track_count(anim="idle"):
    return int(ev(f'{PLAYER}.get_animation("{anim}").get_track_count()'))


def main():
    with Editor() as ed:
        xo_json("node", "create", "/Sprite", "--type", "Sprite2D")
        xo_json("node", "create", "/Cube", "--type", "Node3D")

        # player create
        r = xo_json("animation", "player", "create", "/", "--name", "Anim")
        check("player create", r == {"player_path": "/Anim", "player_name": "Anim"}, r)
        expect_error("player create with a used name", ["animation", "player", "create", "/", "--name", "Anim"],
                     "Parent already has a child named 'Anim'")
        expect_error("player create under a missing parent", ["animation", "player", "create", "/Nope"],
                     "Could not resolve parent node path: /Nope")
        expect_error("player create with a bad name", ["animation", "player", "create", "/", "--name", "a:b"],
                     "playerName may not contain ':'")
        r = xo_json("animation", "player", "create", "/Sprite")
        check("player create with the default name", r["player_path"] == "/Sprite/AnimationPlayer", r)
        ok, u = undo("Create Node")
        check("undo player create", ok and ev('EditorInterface.get_edited_scene_root().has_node("Sprite/AnimationPlayer")')
              == "false", u)

        # create
        r = xo_json("animation", "create", "/Anim", "idle", "--length", "2", "--loop")
        check("create", r == {"player_path": "/Anim", "animation": "idle", "length": 2.0, "loop": True,
                              "loop_mode": "linear", "track_count": 0}, r)
        check("create adds the default library", ev(f"{PLAYER}.get_animation_library_list().size()") == "1")
        ok, u = undo("Add Animation")
        check("undo create removes the animation and the new library", ok and
              ev(f"{PLAYER}.get_animation_library_list().size()") == "0", u)
        xo_json("animation", "create", "/Anim", "idle", "--length", "2", "--loop")
        expect_error("create an existing animation", ["animation", "create", "/Anim", "idle"],
                     "Animation 'idle' already exists; pass --overwrite to replace it")
        r = xo_json("animation", "create", "/Anim", "walk", "--loop-mode", "pingpong")
        check("create --loop-mode", r["loop_mode"] == "pingpong" and r["loop"] and r["length"] == 1.0, r)
        r = xo_json("animation", "create", "/Anim", "walk", "--overwrite", "--length", "3")
        check("create --overwrite", r["length"] == 3.0 and r["loop_mode"] == "none", r)
        ok, u = undo("Add Animation")
        check("undo --overwrite restores the old animation", ok and
              ev(f'{PLAYER}.get_animation("walk").length') == "1.0", u)
        expect_error("create on a node that is not a player", ["animation", "create", "/Sprite", "x"],
                     "Node at '/Sprite' is not an AnimationPlayer")
        expect_error("create on a missing node", ["animation", "create", "/Nope", "x"],
                     "Could not resolve AnimationPlayer path: /Nope")
        expect_error("create with a bad loop mode", ["animation", "create", "/Anim", "x", "--loop-mode", "twice"],
                     "Unsupported loop mode 'twice'; use none, linear, or pingpong")
        expect_error("create with a bad name", ["animation", "create", "/Anim", "a,b"], "animation may not contain ','")
        expect_error("create in a named library", ["animation", "create", "/Anim", "lib/x"],
                     "New animations go into the default library; the name may not contain '/'")
        table = xo("--output", "table", "animation", "create", "/Anim", "table", "--length", "0.5").stdout
        check("create table", table == "player_path\t/Anim\nanimation\ttable\nlength\t0.5\nloop\tfalse\n"
                                       "loop_mode\tnone\ntrack_count\t0\n", table)

        # track add
        r = xo_json("animation", "track", "add", "/Anim", "idle", "--type", "value", "--node", "/Sprite",
                    "--property", "position")
        check("track add", r == {"player_path": "/Anim", "animation": "idle", "track_index": 0, "track_type": "value",
                                 "path": "Sprite:position"}, r)
        r = xo_json("animation", "track", "add", "/Anim", "idle", "--type", "position-3d", "--node", "Cube")
        check("track add position_3d with a relative node", r["track_type"] == "position_3d" and r["path"] == "Cube"
              and r["track_index"] == 1, r)
        ok, u = undo("Add Track")
        check("undo track add", ok and track_count() == 1, u)
        expect_error("track add value needs a property",
                     ["animation", "track", "add", "/Anim", "idle", "--type", "value", "--node", "/Sprite"],
                     "property is required for value tracks")
        expect_error("track add method takes no property",
                     ["animation", "track", "add", "/Anim", "idle", "--type", "method", "--node", "/Sprite",
                      "--property", "x"], "property is only supported for value tracks")
        expect_error("track add with a bad type",
                     ["animation", "track", "add", "/Anim", "idle", "--type", "audio", "--node", "/Sprite"],
                     "Unsupported track type 'audio'")
        expect_error("track add for a missing node",
                     ["animation", "track", "add", "/Anim", "idle", "--type", "method", "--node", "/Nope"],
                     "Could not resolve animated node: /Nope")
        expect_error("track add to a missing animation",
                     ["animation", "track", "add", "/Anim", "none", "--type", "method", "--node", "/Sprite"],
                     "Animation 'none' does not exist")

        # key add (records RESET track by default)
        r = xo_json("animation", "key", "add", "/Anim", "idle", "0", "0.5", "Vector2(1, 2)")
        check("key add", r == {"player_path": "/Anim", "animation": "idle", "track_index": 0, "key_index": 0,
                               "time": 0.5, "reset_tracks": ["Sprite:position"]}, r)
        xo_json("animation", "key", "add", "/Anim", "idle", "0", "0.5", "Vector2(3, 4)", "--transition", "2")
        ok, u = undo("Add Animation Key")
        key = f'{PLAYER}.get_animation("idle").track_get_key_value(0, 0)'
        check("undo of a replaced key restores the old key", ok and ev(key) == "(1.0, 2.0)", u)
        ok, u = undo("Add Animation Key")
        check("undo key add", ok and ev(f'{PLAYER}.get_animation("idle").track_get_key_count(0)') == "0", u)
        expect_error("key add to a missing track", ["animation", "key", "add", "/Anim", "idle", "7", "0", "1"],
                     "trackIndex is out of range")
        expect_error("key add at a negative time", ["animation", "key", "add", "/Anim", "idle", "0", "-1", "1"],
                     "time must be greater than or equal to 0")
        expect_error("key add with a bad value", ["animation", "key", "add", "/Anim", "idle", "0", "0", "Vector2("],
                     "Could not parse value value 'Vector2('")
        table = xo("--output", "table", "animation", "key", "add", "/Anim", "idle", "0", "1", "Vector2(5, 5)").stdout
        check("key add table", table == "player_path\t/Anim\nanimation\tidle\ntrack_index\t0\nkey_index\t0\n"
                                        "time\t1.0\n", table)

        # track add-property / add-method
        keys = '[{"t": 0, "v": "Color(1, 1, 1, 0)", "transition": null}, {"time": 1, "value": "Color(1, 1, 1, 1)", "transition": 0.5}]'
        r = xo_json("animation", "track", "add-property", "/Anim", "idle", "/Sprite", "modulate", "--keys", keys,
                    "--interpolation", "cubic", "--update-mode", "discrete")
        check("track add-property", r == {"player_path": "/Anim", "animation": "idle", "track_index": 1,
                                          "track_type": "value", "path": "Sprite:modulate",
                                          "reset_tracks": ["Sprite:modulate"]}, r)
        # --no-reset and int->float coercion
        r_noreset = xo_json("animation", "track", "add-property", "/Anim", "table", "/Sprite", "rotation",
                            "--keys", '[{"t": 0, "v": "1"}]', "--no-reset")
        check("track add-property --no-reset and int->float coercion",
              "reset_tracks" not in r_noreset and len(r_noreset.get("conversions", [])) == 1, r_noreset)
        undo("Add Property Track")
        # 5-character animation name ("table") must still record RESET tracks (#1).
        r_five = xo_json("animation", "track", "add-property", "/Anim", "table", "/Sprite", "rotation",
                         "--keys", '[{"t": 0, "v": "0.5"}]')
        check("5-char animation name records RESET track",
              r_five.get("reset_tracks") == ["Sprite:rotation"], r_five)
        undo("Add Property Track")
        spec = ed.work / "calls.json"
        spec.write_text('[{"t": 0.5, "method": "set_visible", "args": ["false"]}, {"time": 1, "method": "show"}]')
        r = xo_json("animation", "track", "add-method", "/Anim", "idle", "/Sprite", "--file", str(spec))
        check("track add-method from a file", r["track_type"] == "method" and r["path"] == "Sprite"
              and r["track_index"] == 2, r)
        ok, u = undo("Add Method Track")
        check("undo add-method", ok and track_count() == 2, u)
        xo_json("animation", "track", "add-method", "/Anim", "idle", "/Sprite", "--file", str(spec))
        expect_error("add-property needs keys", ["animation", "track", "add-property", "/Anim", "idle", "/Sprite", "x"],
                     "Provide the JSON inline or with --file.", code=64)
        expect_error("add-property with an empty list",
                     ["animation", "track", "add-property", "/Anim", "idle", "/Sprite", "x", "--keys", "[]"],
                     "Provide at least one key")
        expect_error("add-property key without a value",
                     ["animation", "track", "add-property", "/Anim", "idle", "/Sprite", "x", "--keys", '[{"t": 0}]'],
                     "Invalid JSON: key needs a value (v)", code=64)
        expect_error("add-property with a bad interpolation",
                     ["animation", "track", "add-property", "/Anim", "idle", "/Sprite", "x", "--keys",
                      '[{"t": 0, "v": "1"}]', "--interpolation", "wobble"],
                     "Unsupported interpolation 'wobble'; use nearest, linear, or cubic")
        expect_error("add-method with an empty method",
                     ["animation", "track", "add-method", "/Anim", "idle", "/Sprite", "--calls",
                      '[{"t": 0, "method": " "}]'], "Call method may not be empty")

        # get
        r = xo_json("animation", "get", "/Anim", "idle", "--keys")
        check("get", r["entry"] == {"player_path": "/Anim", "animation": "idle", "length": 2.0, "loop": True,
                                    "loop_mode": "linear", "track_count": 3} and r["autoplay"] is False
              and r["step"] > 0, r["entry"])
        t = r["tracks"]
        check("get tracks", [x["type"] for x in t] == ["value", "value", "method"]
              and t[1]["interpolation"] == "cubic" and t[1]["update_mode"] == "discrete"
              and "update_mode" not in t[2] and t[0]["enabled"], t)
        check("get keys", t[1]["keys"] == [{"index": 0, "time": 0.0, "value": "Color(1, 1, 1, 0)", "transition": 1.0},
                                           {"index": 1, "time": 1.0, "value": "Color(1, 1, 1, 1)", "transition": 0.5}]
              and t[2]["keys"][0]["value"] == '{\n"args": [false],\n"method": &"set_visible"\n}', t)
        r = xo_json("animation", "get", "/Anim", "idle")
        check("get without --keys", all(x["keys"] == [] for x in r["tracks"]) and r["tracks"][1]["key_count"] == 2)
        lines = xo("--output", "table", "animation", "get", "/Anim", "idle", "--keys").stdout.splitlines()
        check("get table", lines[0] == "player_path\t/Anim" and
              "index\ttype\tpath\tenabled\tinterpolation\tkey_count\tkeys" in lines and
              "1\tvalue\tSprite:modulate\ttrue\tcubic\t2\t0.0s=Color(1, 1, 1, 0); 1.0s=Color(1, 1, 1, 1)" in lines,
              lines)
        expect_error("get of a missing animation", ["animation", "get", "/Anim", "none"],
                     "Animation 'none' does not exist")

        # list
        r = xo_json("animation", "list", "/Anim")
        check("list", r["player_path"] == "/Anim" and "autoplay" not in r and
              [a["animation"] for a in r["animations"]] == ["RESET", "idle", "table", "walk"], r)
        table = xo("--output", "table", "animation", "list", "/Anim").stdout.splitlines()
        check("list table", table[0] == "player_path\tanimation\tlength\tloop\tloop_mode\ttrack_count"
              and table[2] == "/Anim\tidle\t2.0\ttrue\tlinear\t3", table)

        # validate
        r = xo_json("animation", "validate", "/Anim")
        check("validate with no issues", r == {"player_path": "/Anim", "checked_animations": 4, "issues": []}, r)
        p = xo("--output", "table", "animation", "validate", "/Anim")
        check("validate table says that there are no issues", "4 animation(s) checked, no issues" in p.stderr, p.stderr)
        xo_json("animation", "track", "add", "/Anim", "walk", "--type", "value", "--node", "/Sprite",
                "--property", "nope")
        r = xo_json("animation", "validate", "/Anim", "walk")
        check("validate finds a missing property", r["checked_animations"] == 1 and r["issues"] == [
            {"animation": "walk", "track_index": 0, "path": "Sprite:nope",
             "problem": "Sprite2D has no property 'nope'"}], r)
        xo_json("eval", f'{PLAYER}.get_animation("walk").track_set_path(0, "Gone:position")\nreturn true')
        r = xo_json("animation", "validate", "/Anim", "walk")
        check("validate finds a missing node",
              r["issues"][0]["problem"] == "node 'Gone' does not resolve from Main", r)
        r = xo_json("animation", "validate", "/Anim", "none")
        check("validate of a missing animation", r["issues"][0]["problem"] == "animation not found", r)

        # autoplay
        r = xo_json("animation", "autoplay", "/Anim", "idle")
        check("autoplay", r == {"player_path": "/Anim", "autoplay": "idle"}, r)
        check("autoplay in list and get", xo_json("animation", "list", "/Anim").get("autoplay") == "idle"
              and xo_json("animation", "get", "/Anim", "idle")["autoplay"] is True)
        ok, u = undo("Set Autoplay")
        check("undo autoplay", ok and ev(f"{PLAYER}.autoplay") == "", u)
        xo_json("animation", "autoplay", "/Anim", "idle")
        r = xo_json("animation", "autoplay", "/Anim", "--clear")
        check("autoplay --clear", r == {"player_path": "/Anim"}, r)
        expect_error("autoplay of a missing animation", ["animation", "autoplay", "/Anim", "none"],
                     "Animation 'none' does not exist")
        expect_error("autoplay needs a name or --clear", ["animation", "autoplay", "/Anim"],
                     "Pass an animation name or --clear.", code=64)

        # preview
        r = xo_json("animation", "preview", "play", "/Anim", "idle")
        check("preview play", r["player_path"] == "/Anim" and r["playing"] and r["current_animation"] == "idle", r)
        time.sleep(0.3)
        r = xo_json("animation", "preview", "pause", "/Anim")
        check("preview pause", not r["playing"] and r["position"] > 0, r)
        r = xo_json("animation", "preview", "play", "/Anim")
        check("preview play the assigned animation", r["playing"] and r["current_animation"] == "idle", r)
        r = xo_json("animation", "preview", "stop", "/Anim")
        check("preview stop", not r["playing"] and "current_animation" not in r, r)
        expect_error("preview of a missing animation", ["animation", "preview", "play", "/Anim", "none"],
                     "Animation 'none' does not exist")
        expect_error("preview with a bad action", ["call", "animationPreview",
                                                   '{"player_path": "/Anim", "action": "rewind"}'],
                     "Unsupported preview action 'rewind'; use play, stop, or pause")

        # A preview changes the animated properties, the same as the editor
        # Play button. Put modulate back for the presets below.
        xo_json("node", "property", "set", "/Sprite", "modulate", "Color(1, 1, 1, 1)")

        # tween
        xo_json("node", "property", "set", "/Sprite", "position", "Vector2(10, 0)")
        steps = [{"path": "/Sprite:position", "to": "Vector2(100, 0)", "duration": 0.5},
                 {"node": "/Sprite", "property": "position", "to": "Vector2(100, 50)", "delay": 0.5, "ease": "cubic"},
                 {"path": "/Sprite:modulate:a", "from": "0.0", "to": "1.0"}]
        r = xo_json("animation", "tween", "/Anim", "move", "--spec", json.dumps(steps), "--loop-mode", "linear")
        check("tween", r["entry"]["track_count"] == 2 and r["entry"]["length"] == 1.5
              and r["entry"]["loop_mode"] == "linear", r["entry"])
        pos = r["tracks"][0]
        check("tween shares one track per property", pos["path"] == "Sprite:position" and pos["key_count"] == 3
              and pos["keys"][0]["value"] == "Vector2(10, 0)" and pos["interpolation"] == "cubic", pos)
        check("tween nested property", r["tracks"][1]["path"] == "Sprite:modulate:a"
              and r["tracks"][1]["keys"][1]["value"] == "1.0", r["tracks"][1])
        ok, u = undo("Create Tween Animation")
        check("undo tween", ok and ev(f'{PLAYER}.has_animation("move")') == "false", u)
        expect_error("tween with a zero duration",
                     ["animation", "tween", "/Anim", "move", "--spec",
                      '[{"path": "/Sprite:position", "to": "Vector2()", "duration": 0}]'],
                     "Tween durations must be > 0")
        expect_error("tween with a bad path", ["animation", "tween", "/Anim", "move", "--spec",
                                               '[{"path": "/Sprite", "to": "1"}]'], "\"path\" must be NODE:PROPERTY",
                     code=64)
        expect_error("tween from a missing property",
                     ["animation", "tween", "/Anim", "move", "--spec", '[{"path": "/Sprite:nope", "to": "1"}]'],
                     "Sprite2D has no property 'nope' to tween from")
        expect_error("tween with an empty property",
                     ["animation", "tween", "/Anim", "move", "--spec", '[{"path": "/Sprite:", "to": "1"}]'],
                     "Tween property may not be empty")
        expect_error("tween with no steps", ["animation", "tween", "/Anim", "move", "--spec", "[]"],
                     "Provide at least one tween step")

        # preset
        r = xo_json("animation", "preset", "/Anim", "fade", "fade-in", "--target", "/Sprite", "--duration", "2")
        k = r["tracks"][0]["keys"]
        check("preset fade-in", r["entry"]["length"] == 2.0 and r["tracks"][0]["path"] == "Sprite:modulate"
              and k[0]["value"] == "Color(1, 1, 1, 0)" and k[1]["value"] == "Color(1, 1, 1, 1)", r)
        r = xo_json("animation", "preset", "/Anim", "slide", "slide", "--target", "/Sprite", "--amount",
                    "Vector2(-50, 0)")
        k = r["tracks"][0]["keys"]
        check("preset slide", r["tracks"][0]["interpolation"] == "cubic" and k[0]["value"] == "Vector2(60, 0)"
              and k[1]["value"] == "Vector2(10, 0)", k)
        r = xo_json("animation", "preset", "/Anim", "shake", "shake", "--target", "/Cube")
        k = r["tracks"][0]["keys"]
        check("preset shake 3D", len(k) == 9 and r["entry"]["length"] == 0.5 and k[1]["value"] == "Vector3(-0.1, 0, 0)"
              and k[8]["value"] == "Vector3(0, 0, 0)", k)
        r = xo_json("animation", "preset", "/Anim", "pulse", "pulse", "--target", "/Sprite", "--amount", "2",
                    "--loop-mode", "pingpong")
        k = r["tracks"][0]["keys"]
        check("preset pulse", r["tracks"][0]["path"] == "Sprite:scale" and k[1]["value"] == "Vector2(2, 2)"
              and r["entry"]["loop_mode"] == "pingpong", r)
        ok, u = undo("Create Preset Animation")
        check("undo preset", ok and ev(f'{PLAYER}.has_animation("pulse")') == "false", u)
        expect_error("preset fade on a 3D node", ["animation", "preset", "/Anim", "f", "fade-out", "--target", "/Cube"],
                     "Fade presets need a CanvasItem target (modulate)")
        expect_error("preset with an unknown kind", ["animation", "preset", "/Anim", "f", "spin", "--target", "/Cube"],
                     "Unknown preset 'spin'; use fade-in, fade-out, slide, shake, or pulse")

        # delete from a second library that shares the Animation
        check("second library", ev(f'var p = {PLAYER}\nvar lib = AnimationLibrary.new()\n'
                                   'lib.add_animation("fade", p.get_animation("fade"))\n'
                                   'p.add_animation_library("b", lib)\nreturn p.has_animation("b/fade")') == "true")
        r = xo_json("animation", "delete", "/Anim", "b/fade")
        check("delete from a shared library", r["deleted"] is True and
              ev(f'{PLAYER}.has_animation("b/fade")') == "false" and ev(f'{PLAYER}.has_animation("fade")') == "true", r)
        ok, u = undo("Remove Animation")
        check("undo delete from a shared library", ok and ev(f'{PLAYER}.has_animation("b/fade")') == "true", u)
        ev(f'{PLAYER}.remove_animation_library("b")')

        # delete
        r = xo_json("animation", "delete", "/Anim", "fade")
        check("delete", r == {"player_path": "/Anim", "animation": "fade", "deleted": True}, r)
        r = xo_json("animation", "delete", "/Anim", "fade")
        check("delete of a missing animation", r == {"player_path": "/Anim", "animation": "fade", "deleted": False}, r)
        ok, u = undo("Remove Animation")
        check("undo delete", ok and ev(f'{PLAYER}.has_animation("fade")') == "true", u)
        table = xo("--output", "table", "animation", "delete", "/Anim", "fade").stdout
        check("delete table", table == "player_path\t/Anim\nanimation\tfade\ndeleted\ttrue\n", table)

        # batch rollback
        steps = [["animation", "create", "/Anim", "batch1"],
                 ["animation", "track", "add", "/Anim", "batch1", "--type", "method", "--node", "/Sprite"],
                 ["animation", "get", "/Anim", "none"]]
        p = xo("batch", "--json", json.dumps(steps), check=False)
        check("batch rolls back animation changes", p.returncode == 31
              and ev(f'{PLAYER}.has_animation("batch1")') == "false", p.stdout)

        # the scene saves the animations
        xo_json("scene", "save")
        text = ed.path("main.tscn").read_text()
        check("scene save keeps the animations", 'type="AnimationPlayer"' in text and '"idle"' in text
              and "Sprite:modulate" in text, text[-400:])
    finish()


if __name__ == "__main__":
    main()
