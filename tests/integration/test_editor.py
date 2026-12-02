#!/usr/bin/env python3
"""Integration test for the editor verbs: selection, mode, output, clear,
undo, redo and screenshot."""

import base64
import json
import os
import time

from harness import HEADLESS, Editor, LineReader, check, expect_error, finish, xo, xo_json

CHANGE_LABEL = """func _run():
\tvar ur = EditorInterface.get_editor_undo_redo()
\tvar label = EditorInterface.get_edited_scene_root().get_node("Label")
\tur.create_action("xo test change")
\tur.add_do_property(label, "text", "changed")
\tur.add_undo_property(label, "text", label.text)
\tur.commit_action()
\treturn label.text
"""

ADD_3D = """func _run():
\tvar root = EditorInterface.get_edited_scene_root()
\tvar box = MeshInstance3D.new()
\tbox.name = "Box"
\tbox.mesh = BoxMesh.new()
\troot.add_child(box)
\tvar cam = Camera3D.new()
\tcam.name = "Cam"
\tcam.position = Vector3(0, 1, 4)
\troot.add_child(cam)
"""


def label_text():
    return xo_json("eval", 'EditorInterface.get_edited_scene_root().get_node("Label").text')["result"]


with Editor() as ed:
    # Selection
    r = xo_json("editor", "selection", "set", "/Label")
    check("selection set", r == {"paths": ["/Label"]}, r)
    r = xo_json("editor", "selection", "get")
    check("selection get", r == {"paths": ["/Label"]}, r)
    r = xo_json("editor", "selection", "set", "--paths-json", '["/", "Label"]', "/Label")
    check("selection set with --paths-json merges paths", r["paths"] == ["/", "/Label"], r)
    lines = xo("--output", "table", "editor", "selection", "get").stdout.splitlines()
    check("selection table output", lines == ["/", "/Label"], lines)
    expect_error("selection set with a missing node", ["editor", "selection", "set", "/Nope"],
                 "Could not resolve selection path(s): /Nope")
    expect_error("selection set needs a path", ["editor", "selection", "set"],
                 "provide at least one selection path", code=64)

    # Mode
    r = xo_json("editor", "mode", "get")
    check("mode get", r["kind"] in ("2d", "3d", "code", "gameplay", "plugin")
          and isinstance(r["available_plugins"], list), r)
    for mode in ("3d", "2d", "code"):
        r = xo_json("editor", "mode", "set", mode)
        check(f"mode set {mode}", r["mode"] == mode and r["kind"] == mode, r)
        check(f"mode get after set {mode}", xo_json("editor", "mode", "get")["mode"] == mode)
    plugins = r["available_plugins"]
    if plugins:
        # Godot 4.7 has an "Asset Store" tab; 4.4 has "AssetLib" (not in headless editors).
        r = xo_json("editor", "mode", "set", plugins[0].lower())
        check("mode set a plugin (case-insensitive)", r["kind"] == "plugin" and r["plugin_name"] == plugins[0]
              and xo_json("editor", "mode", "get").get("plugin_name") == plugins[0], r)
    else:
        expect_error("mode set without plugins", ["editor", "mode", "set", "assetlib"],
                     "no custom editor plugins are available")
    xo_json("editor", "mode", "set", "2d")
    st = xo_json("editor", "state")
    check("editor state reports mode", st.get("mode") == "2d", st)
    dlgs = xo_json("editor", "dialog", "list")
    check("editor dialog list returns array", isinstance(dlgs, list), dlgs)
    # Non-ASCII dialog >2000 bytes must not break UTF-8 JSON (#2), and close ok must press the OK button (#5).
    xo_json("eval", (
        'var d = ConfirmationDialog.new()\n'
        'd.title = "ReviewTest"\n'
        'd.dialog_text = "é".repeat(1200)\n'
        'd.set_meta("ok_fired", false)\n'
        'd.get_ok_button().pressed.connect(func(): d.set_meta("ok_fired", true))\n'
        'EditorInterface.get_base_control().add_child(d)\n'
        'd.popup_centered()\n'
        'return true'
    ))
    st_dlg = xo_json("editor", "state")
    found = [d for d in st_dlg.get("dialogs", []) if d.get("title") == "ReviewTest"]
    check("editor state lists non-ASCII >2000B dialog without UTF-8 error", len(found) == 1, st_dlg)
    if found:
        # Disabled OK button must fail instead of firing pressed (#5).
        xo_json("eval", (
            'for c in EditorInterface.get_base_control().get_children():\n'
            '\tif c is ConfirmationDialog and c.title == "ReviewTest":\n'
            '\t\tc.get_ok_button().disabled = true\n'
            '\t\treturn true\n'
            'return false'
        ))
        expect_error("editor dialog close ok rejects disabled button",
                     ["editor", "dialog", "close", found[0]["id"], "--choice", "ok"],
                     "disabled")
        xo_json("eval", (
            'for c in EditorInterface.get_base_control().get_children():\n'
            '\tif c is ConfirmationDialog and c.title == "ReviewTest":\n'
            '\t\tc.get_ok_button().disabled = false\n'
            '\t\treturn true\n'
            'return false'
        ))
        cl = xo_json("editor", "dialog", "close", found[0]["id"], "--choice", "ok")
        check("editor dialog close ok triggers OK button pressed",
              cl["choice"] == "ok"
              and xo_json("eval", (
                  'for c in EditorInterface.get_base_control().get_children():\n'
                  '\tif c is ConfirmationDialog and c.title == "ReviewTest":\n'
                  '\t\tvar fired = c.get_meta("ok_fired")\n'
                  '\t\tc.queue_free()\n'
                  '\t\treturn fired\n'
                  'return false'
              )).get("result") == "true", cl)
    expect_error("mode set unknown", ["editor", "mode", "set", "nope"], "Unknown editor mode 'nope'")

    # Output and clear
    xo_json("editor", "clear")
    xo_json("eval", 'print("xo-editor-marker")')
    r = xo_json("editor", "output")
    messages = [e["message"] for e in r["entries"]]
    capture = xo_json("eval", "1").get("output_capture") != "unavailable"
    check("output shows printed line", "xo-editor-marker" in messages, messages)
    if capture:
        check("eval statement leaves no parse error in the output", messages == ["xo-editor-marker"], messages)
    check("output has cursor and total", isinstance(r.get("cursor"), int) and r.get("total", 0) >= 1, r)
    if capture:
        entry = next(e for e in r["entries"] if e["message"] == "xo-editor-marker")
        check("output entry fields", entry["kind"] == "stdout" and entry["source"] == "editor"
              and entry["is_warning"] is False and isinstance(entry["date"], float), entry)
    cursor = r["cursor"]
    xo_json("eval", 'print("xo-editor-second")')
    r = xo_json("editor", "output", "--since", str(cursor))
    check("output --since returns only newer entries",
          [e["message"] for e in r["entries"] if e["kind"] == "stdout"] == ["xo-editor-second"], r)
    r = xo_json("editor", "output", "--limit", "1")
    check("output --limit", len(r["entries"]) == 1, r)
    rows = xo("--output", "table", "editor", "output").stdout.splitlines()
    check("output table header", rows and rows[0].startswith("date\tkind\tmessage"), rows[:1])
    if capture:
        xo_json("eval", 'push_error("xo-editor-error")')
        r = xo_json("editor", "output")
        errors = [e for e in r["entries"] if "xo-editor-error" in e["message"]]
        check("output shows errors", errors and errors[0]["kind"] == "error", r)
        r = xo_json("editor", "clear", "--errors")
        check("clear --errors removes errors", r["removed"] >= 1, r)
        r = xo_json("editor", "output")
        check("clear --errors keeps stdout", "xo-editor-second" in [e["message"] for e in r["entries"]]
              and not any("xo-editor-error" in e["message"] for e in r["entries"]), r)
    r = xo_json("editor", "clear")
    check("clear", r["removed"] >= 1, r)
    r = xo_json("editor", "output")
    check("output is empty after clear", r["entries"] == [], r)
    r = xo_json("editor", "clear", "--automation")
    check("clear --automation", r == {"removed": 0}, r)
    expect_error("output with a bad source", ["editor", "output", "--source", "nope"], "Unknown log source 'nope'")

    # --follow prints new entries as NDJSON. With the Logger capture (4.5+) the
    # editor pushes them through the "output" topic; otherwise xo polls.
    import subprocess
    from harness import XO
    info = xo_json("call", "info")
    streams = "output" in info.get("topics", [])
    check("hello lists the output topic when capture is on", streams == capture, info.get("topics"))
    follow = subprocess.Popen([str(XO), "-v", "editor", "output", "--follow", "--limit", "0"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    time.sleep(1.0)
    lines = []
    for i in range(3):
        xo_json("eval", f'print("xo-editor-follow-{i}")')
    reader = LineReader(follow)
    deadline = time.time() + 10
    while time.time() < deadline and len(lines) < 3:
        line = reader.next(deadline - time.time())
        if line and line.strip():
            lines += [e["message"] for e in json.loads(line)["entries"] if e["kind"] == "stdout"]
    follow.kill()
    _, err = follow.communicate()
    check("output --follow streams new entries in order, once each",
          lines == [f"xo-editor-follow-{i}" for i in range(3)], lines)
    check("output --follow uses the stream" if streams else "output --follow polls",
          ("streaming" if streams else "polling") in err, err)
    # --follow --since with a small --limit prints the whole backlog, then new entries.
    cursor = xo_json("editor", "output", "--limit", "0")["cursor"]
    for i in range(5):
        xo_json("eval", f'print("xo-editor-backlog-{i}")')
    follow = subprocess.Popen([str(XO), "editor", "output", "--follow", "--since", str(cursor), "--limit", "2"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    expected = [f"xo-editor-backlog-{i}" for i in range(5)] + ["xo-editor-backlog-new"]
    lines = []
    deadline = time.time() + 10
    printed_new = False
    reader = LineReader(follow)
    while time.time() < deadline and len(lines) < len(expected):
        line = reader.next(min(1.0, deadline - time.time()))
        if line and line.strip():
            lines += [e["message"] for e in json.loads(line)["entries"] if e["kind"] == "stdout"]
        if len(lines) >= 5 and not printed_new:
            xo_json("eval", 'print("xo-editor-backlog-new")')
            printed_new = True
    follow.kill()
    follow.communicate()
    check("output --follow --since prints the whole backlog, then new entries", lines == expected, lines)

    p = xo("call", "subscribe", '{"topic": "nope"}', check=False)
    check("subscribe to an unknown topic fails", p.returncode == 1 and "unknown topic 'nope'" in p.stderr, p.stderr)

    # Undo and redo
    (ed.work / "change.gd").write_text(CHANGE_LABEL)
    r = xo_json("eval", "--file", str(ed.work / "change.gd"))
    check("change through the undo manager", r.get("result") == "changed" and label_text() == "changed", r)
    r = xo_json("editor", "undo")
    check("undo", r["direction"] == "undo" and r["count"] == 1 and r.get("action_name") == "xo test change"
          and label_text() == "xo fixture", r)
    r = xo_json("editor", "redo")
    check("redo", r["direction"] == "redo" and r["count"] == 1 and label_text() == "changed", r)
    r = xo_json("editor", "undo", "--count", "5")
    check("undo --count stops when nothing is left", r["count"] >= 1 and label_text() == "xo fixture", r)
    r = xo_json("editor", "undo")
    check("undo with nothing left", r["count"] == 0 and r.get("message") == "No change", r)
    expect_error("undo --count 0", ["editor", "undo", "--count", "0"], "--count must be greater than zero", code=64)
    table = xo("--output", "table", "editor", "redo").stdout.splitlines()
    check("undo table fields", [l.split("\t")[0] for l in table] ==
          ["direction", "count", "undo_version", "action_name", "message"], table)

    # Screenshots
    shot = ed.work / "shots" / "editor"
    if HEADLESS:
        p = xo("editor", "screenshot", str(shot), check=False)
        check("screenshot in headless exits 1 with 1002", p.returncode == 1 and "headless" in p.stderr, p.stderr)
        p = xo("call", "editorScreenshot", json.dumps({"source": "viewport", "max_resolution": 64,
                                                      "include_image": True, "view_target": "", "coverage": False}),
               check=False)
        check("screenshot error code is 1002", "1002" in p.stderr or "headless" in p.stderr, p.stderr)
    else:
        xo_json("editor", "mode", "set", "2d")
        time.sleep(0.5)
        r = xo_json("editor", "screenshot", "--source", "viewport2d", "--max-resolution", "200", str(shot))
        out = r["shots"][0]["output_path"]
        data = open(out, "rb").read() if os.path.exists(out) else b""
        check("screenshot writes a PNG", out.endswith("editor.png") and data[:8] == b"\x89PNG\r\n\x1a\n", r)
        check("screenshot respects --max-resolution", max(r["shots"][0]["width"], r["shots"][0]["height"]) <= 200, r)
        (ed.work / "add3d.gd").write_text(ADD_3D)
        xo_json("eval", "--file", str(ed.work / "add3d.gd"))
        xo_json("editor", "mode", "set", "3d")
        r = xo_json("editor", "screenshot", "--view-target", "/Box", "--coverage", str(ed.work / "shots" / "cov.png"))
        labels = [s["label"] for s in r["shots"]]
        check("coverage screenshots", labels == ["establishing", "top"] and r["view_target_count"] == 1
              and all(open(s["output_path"], "rb").read(4) == b"\x89PNG" for s in r["shots"])
              and r["shots"][0]["output_path"].endswith("cov-establishing.png"), r)
        r = xo_json("editor", "screenshot", "--source", "cinematic", str(ed.work / "shots" / "cine"))
        check("cinematic screenshot", r["camera_path"] == "Cam" and r["shots"][0]["output_path"].endswith("cine.png"), r)
        r = xo_json("editor", "screenshot", "--source", "viewport", str(ed.work / "shots" / "vp.png"))
        check("3D viewport screenshot", r["source"] == "viewport" and r["shots"][0]["width"] > 0, r)
        xo_json("editor", "selection", "set", "/Box")
        r_auto = xo_json("editor", "screenshot", str(ed.work / "shots" / "auto3d.png"))
        check("auto screenshot selects 3D viewport for selected Node3D",
              r_auto["source"] == "viewport" and r_auto["shots"][0]["width"] > 0, r_auto)
    expect_error("screenshot --coverage needs --view-target", ["editor", "screenshot", "--coverage", str(shot)],
                 "--coverage requires --view-target", code=64)

finish()
