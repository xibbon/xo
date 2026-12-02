#!/usr/bin/env python3
"""End-to-end test of the Phase 3 group A verbs: project setting, autoload,
shader-global, types and class (xoCmdProject.swift), inputmap
(xoCmdInputMap.swift) and signal (xoCmdSignal.swift).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_project.py

The `project` fixture has main.tscn (Main with main.gd, Button, Timer and a
Timer.timeout -> on_hit connection), an autoload script, the script classes
Enemy and Boss, the input action `jump` and the shader global `wind_strength`.
"""

import json
import os
import subprocess

from harness import Editor, check, expect_error, finish, xo, xo_json


def undo():
    return xo_json("editor", "undo")


def redo():
    return xo_json("editor", "redo")


def table(*args):
    return xo(*args, "--output", "table").stdout


def by_name(items, key="name"):
    return {i[key]: i for i in items}


def test_setting(ed):
    r = xo_json("project", "setting", "get", "application/config/name")
    check("setting get", r == {"key": "application/config/name", "value": "xo project fixture"}, r)
    r = xo_json("project", "settings", "get", " application/run/main_scene ")
    check("settings alias, key is trimmed", r == {"key": "application/run/main_scene", "value": "res://main.tscn"}, r)
    expect_error("setting get of a missing key", ["project", "setting", "get", "nope/missing"],
                 "Project setting not found: nope/missing")
    expect_error("setting get with an empty key", ["project", "setting", "get", " "],
                 "Project setting key may not be empty")

    r = xo_json("project", "setting", "set", "display/window/size/viewport_width", "800")
    check("setting set", r == {"key": "display/window/size/viewport_width", "value": "800"}, r)
    r = xo_json("project", "setting", "set", "xo/test/color", "#ff0000")
    check("setting set a color literal", r["value"] == "(1.0, 0.0, 0.0, 1.0)", r)
    r = xo_json("project", "setting", "set", "xo/test/text", '"hello"')
    check("setting set a string", r["value"] == "hello", r)
    text = ed.path("project.godot").read_text()
    check("setting set saves project.godot", "window/size/viewport_width=800" in text and 'text="hello"' in text,
          text)
    expect_error("setting set with an empty value", ["project", "setting", "set", "xo/test/x", " "],
                 "Project setting value may not be empty")
    expect_error("setting set that does not parse", ["project", "setting", "set", "xo/test/x", "hello world"],
                 "Could not parse project setting value 'hello world'")
    expect_error("setting set to null", ["project", "setting", "set", "xo/test/text", "null"],
                 "Project setting value may not be null")
    check("a null setting changes nothing", 'text="hello"' in ed.path("project.godot").read_text())
    out = table("project", "setting", "get", "xo/test/text")
    check("setting table output", out == "key\txo/test/text\nvalue\thello\n", out)


def test_autoload(ed):
    check("autoload list is empty", xo_json("project", "autoload", "list") == [])
    r = xo_json("project", "autoload", "add", "GameState", "autoloads/game_state.gd")
    check("autoload add", r == {"name": "GameState", "path": "res://autoloads/game_state.gd", "global": True}, r)
    r = xo_json("project", "autoload", "add", "Helper", "res://autoloads/game_state.gd", "--no-global")
    check("autoload add --no-global", r["global"] is False, r)
    r = xo_json("project", "autoload", "list")
    check("autoload list", r == [{"name": "GameState", "path": "res://autoloads/game_state.gd", "global": True},
                                 {"name": "Helper", "path": "res://autoloads/game_state.gd", "global": False}], r)
    text = ed.path("project.godot").read_text()
    check("autoload add saves project.godot",
          'GameState="*res://autoloads/game_state.gd"' in text and 'Helper="res://autoloads/game_state.gd"' in text,
          text)
    out = table("project", "autoload", "list")
    check("autoload list table", out.splitlines()[0] == "name\tpath\tglobal" and
          "GameState\tres://autoloads/game_state.gd\ttrue" in out, out)

    u = undo()
    check("undo autoload add", u.get("action_name") == "Add Autoload" and
          [a["name"] for a in xo_json("project", "autoload", "list")] == ["GameState"], u)
    check("undo saves project.godot", "Helper=" not in ed.path("project.godot").read_text())
    redo()
    check("redo autoload add", len(xo_json("project", "autoload", "list")) == 2)

    expect_error("autoload add of an existing name", ["project", "autoload", "add", "GameState", "autoloads/game_state.gd"],
                 "Autoload already exists: GameState")
    expect_error("autoload add of a missing script", ["project", "autoload", "add", "Foo", "res://nope.gd"],
                 "Autoload script does not exist: res://nope.gd")
    expect_error("autoload add with an engine class name", ["project", "autoload", "add", "Node", "autoloads/game_state.gd"],
                 "Must not collide with an existing engine class name.")
    expect_error("autoload add with a script class name", ["project", "autoload", "add", "Enemy", "autoloads/game_state.gd"],
                 "Must not collide with an existing global script class name.")
    expect_error("autoload add with a keyword", ["project", "autoload", "add", "func", "autoloads/game_state.gd"],
                 "Keyword cannot be used as an Autoload name.")
    expect_error("autoload add with a bad identifier", ["project", "autoload", "add", "1abc", "autoloads/game_state.gd"],
                 "Must be a valid Unicode identifier.")
    expect_error("autoload add with a slash", ["project", "autoload", "add", "a/b", "autoloads/game_state.gd"],
                 "Autoload name may not contain '/'")

    r = xo_json("project", "autoload", "remove", "Helper")
    check("autoload remove", r == {"name": "Helper", "path": "res://autoloads/game_state.gd", "global": False}, r)
    check("autoload remove changes the list", [a["name"] for a in xo_json("project", "autoload", "list")] == ["GameState"])
    u = undo()
    check("undo autoload remove", u.get("action_name") == "Remove Autoload" and
          [a["name"] for a in xo_json("project", "autoload", "list")] == ["GameState", "Helper"], u)
    expect_error("autoload remove of a missing name", ["project", "autoload", "remove", "Nope"],
                 "Autoload does not exist: Nope")


def test_shader_globals(ed):
    r = xo_json("project", "shader-global", "list")
    check("shader-global list", r == [{"name": "wind_strength", "type": "float", "value": "0.25"}], r)
    r = xo_json("project", "shader-global", "add", "tint", "--type", "Color", "Color(1, 0, 0, 1)")
    check("shader-global add", r == {"name": "tint", "type": "color", "value": "(1.0, 0.0, 0.0, 1.0)"}, r)
    r = xo_json("project", "shader-global", "add", "xf", "--type", "transform3d",
                "Transform3D(1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0)")
    check("shader-global add transform", r["type"] == "transform_3d", r)
    text = ed.path("project.godot").read_text()
    check("shader-global add writes the Godot type name", '"type": "transform"' in text and '"type": "color"' in text,
          text)
    r = xo_json("project", "shader-globals", "get", "tint")
    check("shader-global get", r["value"] == "(1.0, 0.0, 0.0, 1.0)", r)
    r = xo_json("project", "shader-global", "set", "tint", "Color(0, 1, 0, 1)")
    check("shader-global set", r == {"name": "tint", "type": "color", "value": "(0.0, 1.0, 0.0, 1.0)"}, r)
    u = undo()
    check("undo shader-global set", u.get("action_name") == "Set Shader Global" and
          xo_json("project", "shader-global", "get", "tint")["value"] == "(1.0, 0.0, 0.0, 1.0)", u)
    r = xo_json("project", "shader-global", "remove", "xf")
    check("shader-global remove", r["name"] == "xf" and r["type"] == "transform_3d", r)
    check("shader-global remove changes the list",
          [g["name"] for g in xo_json("project", "shader-global", "list")] == ["tint", "wind_strength"])
    u = undo()
    check("undo shader-global remove", u.get("action_name") == "Remove Shader Global" and
          [g["name"] for g in xo_json("project", "shader-global", "list")] == ["tint", "wind_strength", "xf"], u)
    out = table("project", "shader-global", "list")
    check("shader-global list table", out.splitlines()[0] == "name\ttype\tvalue" and "wind_strength\tfloat\t0.25" in out,
          out)

    expect_error("shader-global add of an existing name", ["project", "shader-global", "add", "tint", "--type", "float", "1"],
                 "Shader global already exists: tint")
    expect_error("shader-global add with an unknown type", ["project", "shader-global", "add", "q", "--type", "nope", "1"],
                 "Unknown shader global type: nope")
    expect_error("shader-global add needs --type", ["project", "shader-global", "add", "q", "1"], "--type", code=64)
    expect_error("shader-global get of a missing name", ["project", "shader-global", "get", "nope"],
                 "Shader global does not exist: nope")
    expect_error("shader-global set of a missing name", ["project", "shader-global", "set", "nope", "1"],
                 "Shader global does not exist: nope")
    expect_error("shader-global remove of a missing name", ["project", "shader-global", "remove", "nope"],
                 "Shader global does not exist: nope")
    expect_error("shader-global name with a slash", ["project", "shader-global", "get", "a/b"],
                 "Shader global name may not contain '/'")


def test_types():
    r = xo_json("project", "types")
    types = by_name(r, "type")
    check("types lists engine classes", types.get("Node", {}).get("kind") == "native" and
          types["Node"]["parent_class"] == "Object" and types["Node"]["can_instantiate"], types.get("Node"))
    check("types lists script classes", types.get("Enemy") == {
        "type": "Enemy", "parent_class": "CharacterBody2D", "kind": "script", "can_instantiate": True,
        "is_abstract": False, "path": "res://scripts/enemy.gd"}, types.get("Enemy"))
    check("types gives Boss the engine base", types.get("Boss", {}).get("parent_class") == "CharacterBody2D",
          types.get("Boss"))
    check("AnimationMixer is abstract", types.get("AnimationMixer", {}).get("is_abstract") is True,
          types.get("AnimationMixer"))
    names = [t["type"] for t in r]
    check("types are sorted", names == sorted(names, key=str.lower), names[:10])

    r = xo_json("project", "types", "--basenode", "Enemy")
    check("types --basenode with a script class", [t["type"] for t in r] == ["Boss", "Enemy"], r)
    r = xo_json("project", "types", "--basenode", "CharacterBody2D", "--docs")
    names = [t["type"] for t in r]
    check("types --basenode with an engine class", names == ["Boss", "CharacterBody2D", "Enemy"], names)
    check("types --docs has a docs field", all("docs" in t for t in r), r)
    expect_error("types with an unknown base", ["project", "types", "--basenode", "Nope"], "Unknown base type: Nope")
    out = table("project", "types", "--basenode", "Enemy")
    check("types table", out.splitlines()[0] == "type\tparent_class\tkind\tcan_instantiate\tis_abstract\tpath\tdocs" and
          out.splitlines()[1].startswith("Boss\tCharacterBody2D\tscript\ttrue\tfalse\tres://scripts/boss.gd"), out)


def test_class():
    r = xo_json("project", "class", "Timer")
    check("class of an engine class", r["name"] == "Timer" and r["kind"] == "native" and
          r["parent_class"] == "Node" and r["ancestors"] == ["Node", "Object"] and r["can_instantiate"], r["ancestors"])
    methods = by_name(r["methods"])
    check("class methods", methods.get("start", {}).get("args") == [
        {"name": "time_sec", "type": "float", "default_value": "-1"}] and methods["start"]["return_type"] == "void",
          methods.get("start"))
    check("class const qualifier", "const" in methods.get("get_wait_time", {}).get("qualifiers", []),
          methods.get("get_wait_time"))
    props = by_name(r["properties"])
    check("class properties with defaults", props.get("wait_time", {}).get("default_value") == "1.0" and
          props["wait_time"]["type"] == "float", props.get("wait_time"))
    check("class signals", [s["name"] for s in r["signals"]] == ["timeout"], r["signals"])
    check("class enums", r["enums"] and r["enums"][0]["name"] == "TimerProcessCallback" and
          r["enums"][0]["values"][0] == {"name": "TIMER_PROCESS_PHYSICS", "value": "0"}, r["enums"])
    check("class without --inherited has only own members", all(p["declared_in"] == "Timer" for p in r["properties"]))
    check("class has no docs by default", "brief_description" not in r and "description" not in methods["start"])

    r = xo_json("project", "class", "Node2D", "--inherited")
    declared = {p["declared_in"] for p in r["properties"]}
    check("class --inherited", {"Node2D", "CanvasItem", "Node"} <= declared, sorted(declared))
    check("class inheritors", "Sprite2D" in r["inheritors"] and r["inheritors"] == sorted(r["inheritors"]),
          r["inheritors"][:5])

    r = xo_json("project", "class", "Timer", "--docs")
    check("class --docs", r.get("brief_description") == "A countdown timer." and
          by_name(r["methods"])["start"].get("description"), r.get("brief_description"))

    r = xo_json("project", "class", "Enemy")
    check("class of a script class", r["kind"] == "script" and r["path"] == "res://scripts/enemy.gd" and
          r["parent_class"] == "CharacterBody2D" and r["ancestors"] == ["CharacterBody2D"], r)
    check("script class members", [p["name"] for p in r["properties"]] == ["health"] and
          [m["name"] for m in r["methods"]] == ["hit"] and [s["name"] for s in r["signals"]] == ["died"] and
          r["constants"] == [{"name": "MAX_HEALTH", "value": "5"}], r)
    r = xo_json("project", "class", "Boss", "--inherited")
    check("script class --inherited", r["ancestors"][:2] == ["res://scripts/enemy.gd", "CharacterBody2D"] and
          r["ancestors"][-1] == "Object" and any(p["declared_in"] == "CharacterBody2D" for p in r["properties"]),
          r["ancestors"])
    out = table("project", "class", "Enemy")
    check("class table", "ancestors\tCharacterBody2D\n" in out and "signals\tdied(by: Node)\n" in out and
          "constants\tMAX_HEALTH = 5\n" in out, out)
    expect_error("class of an unknown name", ["project", "class", "Nope"], "Unknown class: Nope")
    expect_error("class with an empty name", ["project", "class", " "], "Class name may not be empty")


def action(name, builtin=False):
    actions = xo_json("inputmap", "list", *(["--include-builtin"] if builtin else []))
    return by_name(actions).get(name)


def test_inputmap(ed):
    r = xo_json("inputmap", "list")
    check("inputmap list", r == [{"name": "jump", "deadzone": 0.5, "builtin": False, "events": []}], r)
    r = xo_json("inputmap", "list", "--include-builtin")
    ui = by_name(r).get("ui_accept")
    check("inputmap list --include-builtin", ui and ui["builtin"] is True and ui["events"], ui)

    r = xo_json("inputmap", "bind", "jump", "--key", "Space")
    ev = r["action"]["events"][0]
    # The description is InputEvent.as_text(): "Space - Physical" on 4.5+,
    # "Space (Physical)" on 4.4.
    SPACE = ev.get("description") if ev.get("description") in ("Space - Physical", "Space (Physical)") else "?"
    check("bind a key", r["changed"] and ev == {"type": "key", "key": "Space", "key_mode": "physical", "modifiers": [],
                                                "device": -1, "description": SPACE}, r)
    r = xo_json("inputmap", "bind", "jump", "--mouse", "left", "--mods", "ctrl,shift")
    ev = r["action"]["events"][1]
    check("bind a mouse button", ev["type"] == "mouse_button" and ev["button"] == "left" and
          ev["modifiers"] == ["ctrl", "shift"], ev)
    r = xo_json("inputmap", "bind", "jump", "--joy-axis", "1", "--value", "-1")
    ev = r["action"]["events"][2]
    check("bind a joypad axis", ev["type"] == "joy_axis" and ev["axis"] == 1 and ev["axis_value"] == -1.0, ev)
    r = xo_json("inputmap", "bind", "jump", "--joy-button", "0", "--device", "2")
    ev = r["action"]["events"][3]
    check("bind a joypad button", ev["type"] == "joy_button" and ev["joy_button"] == 0 and ev["device"] == 2, ev)
    r = xo_json("inputmap", "bind", "jump", "--key", "S", "--mods", "ctrl", "--keycode")
    ev = r["action"]["events"][4]
    check("bind a keycode", ev["key_mode"] == "keycode" and ev["key"] == "S" and ev["modifiers"] == ["ctrl"], ev)
    expect_error("bind twice", ["inputmap", "bind", "jump", "--key", "Space"],
                 f"'jump' already has this binding ({SPACE})")
    r = xo_json("inputmap", "bind", "jump", "--key", "Space", "--ensure")
    check("bind --ensure", r["changed"] is False and len(r["action"]["events"]) == 5, r)
    text = ed.path("project.godot").read_text()
    check("bind saves project.godot", "InputEventKey" in text and "InputEventJoypadMotion" in text, text)
    # The editor saves through a new file in the same folder, so a folder where
    # no file can be added makes the save fail. Windows ignores the mode of a
    # folder, so there an ACL entry denies "add file" (WD) to the user.
    folder = ed.path("project.godot").parent
    mode = folder.stat().st_mode
    user = os.environ.get("USERNAME", "")
    if os.name == "nt":
        subprocess.run(["icacls", str(folder), "/deny", f"{user}:(WD)"], check=True, capture_output=True)
    else:
        folder.chmod(0o555)
    try:
        expect_error("bind reports a failed save", ["inputmap", "bind", "jump", "--key", "F9"],
                     "Could not save project settings")
    finally:
        if os.name == "nt":
            subprocess.run(["icacls", str(folder), "/remove:d", user], check=True, capture_output=True)
        else:
            folder.chmod(mode)
    undo()
    check("undo of the failed bind", len(action("jump")["events"]) == 5 and "F9" not in str(action("jump")))

    out = table("inputmap", "list")
    check("inputmap list table", out.splitlines()[0] == "name\tdeadzone\tbuiltin\tevents" and
          f"[0] {SPACE}; [1] Ctrl+Shift+Left Mouse Button" in out, out)
    out = table("inputmap", "bind", "jump", "--key", "Space", "--ensure")
    check("bind table prints the action", out.startswith("name\tjump\ndeadzone\t0.5\nbuiltin\tfalse\nevents\t[0]"), out)

    u = undo()
    check("undo bind", u.get("action_name") == "Change Input Action Event(s)" and len(action("jump")["events"]) == 4, u)
    check("undo of bind saves project.godot", '"keycode":83' not in ed.path("project.godot").read_text())
    redo()
    check("redo bind", len(action("jump")["events"]) == 5)

    r = xo_json("inputmap", "unbind", "jump", "--index", "1")
    check("unbind --index", r["changed"] and [e["type"] for e in r["action"]["events"]] ==
          ["key", "joy_axis", "joy_button", "key"], r)
    r = xo_json("inputmap", "unbind", "jump", "--joy-button", "0")
    check("unbind an event on any device", r["changed"] and len(r["action"]["events"]) == 3, r)
    r = xo_json("inputmap", "unbind", "jump", "--joy-button", "0")
    check("unbind a missing event", r["changed"] is False, r)
    expect_error("unbind a bad index", ["inputmap", "unbind", "jump", "--index", "9"], "'jump' has no binding at index 9")
    expect_error("unbind needs one mode", ["inputmap", "unbind", "jump"],
                 "Specify exactly one of an event, --index, or --all.", code=64)
    expect_error("unbind with two modes", ["inputmap", "unbind", "jump", "--all", "--index", "0"],
                 "Specify exactly one of an event, --index, or --all.", code=64)
    r = xo_json("inputmap", "unbind", "jump", "--all")
    check("unbind --all", r["changed"] and r["action"]["events"] == [], r)
    undo()
    check("undo unbind --all", len(action("jump")["events"]) == 3)

    r = xo_json("inputmap", "add", "run", "--deadzone", "0.2")
    check("add", r == {"action": {"name": "run", "deadzone": 0.2, "builtin": False, "events": []}, "changed": True}, r)
    expect_error("add twice", ["inputmap", "add", "run"], "Input action 'run' already exists")
    r = xo_json("inputmap", "add", "run", "--ensure")
    check("add --ensure", r["changed"] is False, r)
    expect_error("add with a bad deadzone", ["inputmap", "add", "walk", "--deadzone", "2"],
                 "Deadzone must be between 0 and 1")
    expect_error("add with a bad name", ["inputmap", "add", "a/b"], "Invalid input action name 'a/b'")
    u = undo()
    check("undo add", u.get("action_name") == "Add Input Action" and action("run") is None, u)
    redo()

    r = xo_json("inputmap", "deadzone", "run", "0.7")
    check("deadzone", r["changed"] and r["action"]["deadzone"] == 0.7, r)
    r = xo_json("inputmap", "deadzone", "run", "0.7")
    check("deadzone with the same value", r["changed"] is False, r)
    expect_error("deadzone out of range", ["inputmap", "deadzone", "run", "1.5"], "Deadzone must be between 0 and 1")
    expect_error("deadzone of a missing action", ["inputmap", "deadzone", "nope", "0.1"], "Unknown input action: nope")

    r = xo_json("inputmap", "rename", "jump", "leap")
    check("rename", r["changed"] and r["action"]["name"] == "leap" and len(r["action"]["events"]) == 3, r)
    names = [a["name"] for a in xo_json("inputmap", "list")]
    check("rename keeps the order", names == ["leap", "run"], names)
    expect_error("rename to an existing name", ["inputmap", "rename", "leap", "run"], "Input action 'run' already exists")
    expect_error("rename of a missing action", ["inputmap", "rename", "nope", "x"], "Unknown input action: nope")
    u = undo()
    check("undo rename", u.get("action_name") == "Rename Input Action" and action("jump") and action("leap") is None, u)

    r = xo_json("inputmap", "remove", "run")
    check("remove", r == {"name": "run", "removed": True}, r)
    r = xo_json("inputmap", "remove", "run")
    check("remove a missing action", r == {"name": "run", "removed": False}, r)
    out = table("inputmap", "remove", "run")
    check("remove table", out == "name\trun\nremoved\tfalse\n", out)
    u = undo()
    check("undo remove", u.get("action_name") == "Erase Input Action" and action("run") is not None, u)

    expect_error("bind to a missing action", ["inputmap", "bind", "nope", "--key", "A"],
                 "Unknown input action: nope; create it with `xo inputmap add`")
    expect_error("bind an unknown key", ["inputmap", "bind", "jump", "--key", "Nope"], "Unknown key 'Nope'")
    expect_error("bind an unknown mouse button", ["inputmap", "bind", "jump", "--mouse", "thumb"],
                 "Unknown mouse button 'thumb'")
    expect_error("bind an unknown modifier", ["inputmap", "bind", "jump", "--key", "A", "--mods", "hyper"],
                 "Unknown modifier 'hyper'; use ctrl, shift, alt, meta")
    expect_error("bind needs one event", ["inputmap", "bind", "jump"],
                 "Specify exactly one of --key, --mouse, --joy-button, or --joy-axis.", code=64)
    expect_error("bind --keycode with --label", ["inputmap", "bind", "jump", "--key", "A", "--keycode", "--label"],
                 "--keycode and --label are mutually exclusive.", code=64)

    # A batch rolls back input map changes (they are in the global history).
    steps = [["inputmap", "add", "batch_action"], ["inputmap", "bind", "batch_action", "--key", "B"],
             ["inputmap", "bind", "batch_action", "--key", "Nope"]]
    p = xo("batch", "--json", json.dumps(steps), check=False)
    out = json.loads(p.stdout) if p.stdout.strip().startswith("{") else {}
    check("batch rolls back inputmap steps", p.returncode == 31 and out.get("rolled_back") and
          action("batch_action") is None, p.stdout + p.stderr)


def connection_count(path, signal):
    return by_name(xo_json("signal", "list", path))[signal]["connection_count"]


def test_signal():
    r = xo_json("signal", "list", "/")
    signals = by_name(r)
    check("signal list has script signals", signals.get("scored") == {
        "name": "scored", "class_name": "res://main.gd", "arguments": "(points: int, reason: String)",
        "argument_count": 2, "connection_count": 0}, signals.get("scored"))
    check("signal list has engine signals", signals.get("visibility_changed", {}).get("class_name") == "CanvasItem",
          signals.get("visibility_changed"))
    names = [s["name"] for s in r]
    check("signal list is sorted", names == sorted(names, key=str.lower), names[:5])
    check("signal list counts saved connections", connection_count("/Timer", "timeout") == 1)
    out = table("signal", "list", "/Timer")
    check("signal list table", out.splitlines()[0] == "name\tclass_name\targuments\targument_count\tconnection_count" and
          "timeout\tTimer\t()\t0\t1" in out, out)
    expect_error("signal list of a missing node", ["signal", "list", "/Nope"], "Could not resolve node path: /Nope")

    args = ["--signal", "pressed", "--source", "/Button", "--target", "/", "--method", "_on_button_pressed"]
    r = xo_json("signal", "connect", *args)
    check("signal connect", r == {"signal": "pressed", "source": "/Button", "target": "/",
                                  "method": "_on_button_pressed"}, r)
    check("signal connect adds a connection", connection_count("/Button", "pressed") == 1)
    expect_error("signal connect twice", ["signal", "connect", *args], "Signal connection already exists")
    u = undo()
    check("undo signal connect", u.get("action_name") == "Connect pressed to _on_button_pressed" and
          connection_count("/Button", "pressed") == 0, u)
    redo()
    check("redo signal connect", connection_count("/Button", "pressed") == 1)

    out = table("signal", "disconnect", *args)
    check("signal disconnect (table)", out == "signal\tpressed\nsource\t/Button\ntarget\t/\nmethod\t_on_button_pressed\n",
          out)
    check("signal disconnect removes the connection", connection_count("/Button", "pressed") == 0)
    u = undo()
    check("undo signal disconnect", u.get("action_name") == "Disconnect method" and
          connection_count("/Button", "pressed") == 1, u)
    r = xo_json("signal", "disconnect", "--signal", "timeout", "--source", "/Timer", "--target", "/", "--method", "on_hit")
    check("signal disconnect of a scene connection", r["method"] == "on_hit" and connection_count("/Timer", "timeout") == 0)

    base = ["signal", "connect", "--source", "/Button", "--target", "/"]
    expect_error("connect to a missing method", [*base, "--signal", "pressed", "--method", "nope"],
                 "Target method not found: nope")
    expect_error("connect an unknown signal", [*base, "--signal", "nope", "--method", "on_hit"],
                 "Unknown signal 'nope' on /Button")
    expect_error("connect with a bad method name", [*base, "--signal", "pressed", "--method", "a b"],
                 "Method name must be a valid identifier")
    expect_error("connect from a missing node", ["signal", "connect", "--signal", "pressed", "--source", "/X",
                                                 "--target", "/", "--method", "on_hit"],
                 "Could not resolve source node path: /X")
    expect_error("connect to a missing node", ["signal", "connect", "--signal", "pressed", "--source", "/Button",
                                               "--target", "/X", "--method", "on_hit"],
                 "Could not resolve target node path: /X")
    expect_error("connect needs --signal", ["signal", "connect", "--source", "/Button", "--target", "/",
                                            "--method", "on_hit"], "--signal", code=64)
    expect_error("disconnect of a missing connection", ["signal", "disconnect", "--signal", "pressed", "--source",
                                                        "/Button", "--target", "/", "--method", "on_hit"],
                 "Signal connection not found")

    # The connection is saved with the scene.
    xo_json("signal", "connect", "--signal", "pressed", "--source", "/Button", "--target", "/", "--method", "on_hit")
    xo_json("scene", "save")
    return True


def main():
    with Editor(fixture="project") as ed:
        test_setting(ed)
        test_autoload(ed)
        test_shader_globals(ed)
        test_types()
        test_class()
        test_inputmap(ed)
        test_signal()
        text = ed.path("main.tscn").read_text()
        check("scene save keeps the new connection",
              '[connection signal="pressed" from="Button" to="." method="on_hit"]' in text and
              'signal="timeout"' not in text, text)
    finish()


if __name__ == "__main__":
    main()
