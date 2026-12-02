#!/usr/bin/env python3
"""End-to-end test of the file, script and path verbs.

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_file.py
"""

import json

import os
import secrets
import struct
import zlib

from harness import Editor, check, expect_error, finish, tcp_endpoint, xo, xo_json


def tiny_png():
    """A valid 1x1 RGBA PNG."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    header = struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"\x00\xff\x00\x00\xff"))
            + chunk(b"IEND", b""))


def same_file(a, b):
    return os.path.realpath(a) == os.path.realpath(str(b))

GOOD = """class_name XoGood
extends Node

const SPEED = 3
signal hit(amount: int)
@export var health: int = 10
var label: String = "x"

func damage(amount: int) -> String:
\treturn str(amount)

static func make() -> void:
\tpass
"""

BAD = "extends Node\n\nfunc broken():\n\tvar x = \n"


# A TCP listener lets the test use `--connect`, where send and get move the
# file contents inline. Port 0 picks a free port.
TCP_TOKEN = secrets.token_hex(32)
os.environ["XO_TCP_LISTEN"] = "127.0.0.1:0"
os.environ["XO_TCP_TOKEN"] = TCP_TOKEN
MAX_INLINE = 32 * 1024 * 1024

with Editor() as ed:
    local = ed.work / "local"
    local.mkdir()

    # path resolve
    r = xo_json("path", "resolve", "res://main.tscn")
    check("path resolve", r["path"] == "res://main.tscn" and same_file(r["resolved_path"], ed.path("main.tscn")), r)
    r = xo_json("path", "resolve", "main.tscn")
    check("path resolve without res://", r["path"] == "res://main.tscn", r)
    expect_error("path resolve outside the project", ["path", "resolve", "res://../secret.txt"], "inside the project")

    # file send / get
    src = local / "notes.txt"
    src.write_bytes(b"one\ntwo\nthree\n")  # write_text writes CRLF on Windows
    r = xo_json("file", "send", str(src), "res://data/notes.txt")
    check("file send", r["godot_path"] == "res://data/notes.txt" and r["byte_count"] == 14
          and ed.path("data/notes.txt").read_text() == "one\ntwo\nthree\n", r)
    expect_error("file send missing local file", ["file", "send", str(local / "nope.txt"), "res://x.txt"],
                 "Local source file not found")
    expect_error("file send over an open scene", ["file", "send", str(src), "res://main.tscn"],
                 "Cannot overwrite an open scene file")
    expect_error("file send outside the project", ["file", "send", str(src), "res://../escape.txt"],
                 "inside the project")

    # A relative local path is relative to the working directory of xo.
    r = xo_json("file", "get", "res://data/notes.txt", "copy/notes.txt", cwd=str(local))
    check("file get", (local / "copy" / "notes.txt").read_text() == "one\ntwo\nthree\n"
          and same_file(r["local_path"], local / "copy" / "notes.txt"), r)
    expect_error("file get missing", ["file", "get", "res://missing.txt", str(local / "m.txt")], "Godot file not found")

    # file read
    r = xo_json("file", "read", "res://data/notes.txt", "--offset", "1", "--limit", "1")
    check("file read with offset and limit", r["content"] == "two\n" and r["total_lines"] == 3
          and r["returned_lines"] == 1 and r["offset"] == 1 and r["limit"] == 1, r)
    p = xo("--output", "table", "file", "read", "res://data/notes.txt")
    check("file read table prints the content", p.stdout == "one\ntwo\nthree\n", p.stdout)
    expect_error("file read missing", ["file", "read", "res://missing.txt"], "Could not open file: res://missing.txt")
    expect_error("file read negative offset", ["file", "read", "res://data/notes.txt", "--offset", "-1"],
                 "--offset must be 0 or greater", code=64)

    # file edit
    r = xo_json("file", "edit", "res://data/notes.txt", "--old-text", "one", "--new-text", "1",
                "--old-text", "three", "--new-text", "3")
    check("file edit", r["edits_applied"] == 2 and ed.path("data/notes.txt").read_text() == "1\ntwo\n3\n", r)
    expect_error("file edit missing text", ["file", "edit", "res://data/notes.txt", "--old-text", "zzz",
                                            "--new-text", "y"], "Could not find oldText for edit 1")
    ed.path("data/dup.txt").write_text("a a\n")
    expect_error("file edit ambiguous text", ["file", "edit", "res://data/dup.txt", "--old-text", "a",
                                              "--new-text", "b"], "appears 2 times")
    expect_error("file edit overlapping", ["file", "edit", "res://data/notes.txt", "--old-text", "two",
                                           "--new-text", "x", "--old-text", "wo", "--new-text", "y"],
                 "must not overlap")
    expect_error("file edit unpaired", ["file", "edit", "res://data/notes.txt", "--old-text", "two"],
                 "matching --new-text", code=64)

    # script create / check / outline / patch
    r = xo_json("script", "create", "res://scripts/good.gd", "--string", GOOD)
    check("script create", r["check"] == "full" and r["diagnostics"] == [] and r["byte_count"] == len(GOOD)
          and ed.path("scripts/good.gd").read_text() == GOOD, r)
    expect_error("script create onto an existing file", ["script", "create", "res://scripts/good.gd", "--string", GOOD],
                 "a file already exists")
    bad_src = local / "bad.gd"
    bad_src.write_text(BAD)
    r = xo_json("script", "create", "res://scripts/bad.gd", "--source", str(bad_src))
    diag = r.get("diagnostics") or []
    capture = xo_json("eval", "1").get("output_capture") != "unavailable"
    if capture:
        check("script create reports a parse error", r["check"] == "partial" and len(diag) == 1
              and diag[0]["severity"] == "error" and diag[0]["line"] == 4 and "Expected" in diag[0]["message"], r)
    else:
        check("script create reports an error", r["check"] == "partial" and len(diag) == 1, r)

    # script create already starts a scan, so the class can be there before this call.
    r = xo_json("file", "scan", "--wait")
    classes = xo_json("eval", "ProjectSettings.get_global_class_list().map(func(c): return c[\"class\"])")
    check("file scan registers the new class", r["scanning"] is False and "XoGood" in classes.get("result", ""),
          [r, classes])
    r = xo_json("file", "scan")
    check("file scan without wait", r["script_classes_added"] == [], r)

    r = xo_json("script", "check", "res://scripts/good.gd")
    check("script check good", r["check"] == "full" and r["diagnostics"] == [] and "damage" in r["functions"]
          and "make" in r["functions"], r)
    # class_name and extends on one line (the 4.4 path removes class_name).
    one_line = "class_name XoOneLine extends Node\n\nfunc ping() -> int:\n\treturn 1\n"
    xo_json("script", "create", "res://scripts/one_line.gd", "--string", one_line)
    xo("file", "scan", "--wait")
    r = xo_json("script", "check", "res://scripts/one_line.gd")
    check("script check with class_name and extends on one line", r["check"] == "full" and r["diagnostics"] == []
          and "ping" in r["functions"], r)
    ed.path("scripts/one_line.gd").unlink()
    xo("file", "scan", "--wait")
    r = xo_json("script", "check", "res://scripts/bad.gd")
    check("script check bad", r["check"] == "partial" and r["diagnostics"][0]["severity"] == "error", r)
    expect_error("script check missing", ["script", "check", "res://nope.gd"], "Could not open file")

    r = xo_json("script", "outline", "res://scripts/good.gd")
    methods = {m["name"]: m for m in r["methods"]}
    props = {p["name"]: p for p in r["properties"]}
    check("script outline", r["class_name"] == "XoGood" and r["base_class"] == "Node"
          and methods["damage"]["return_type"] == "String" and methods["damage"]["args"] == [{"name": "amount", "type": "int"}]
          and methods["make"]["is_static"] and r["signals"][0]["name"] == "hit"
          and props["health"] == {"name": "health", "type": "int", "exported": True}
          and props["label"]["exported"] is False and r["constants"] == [{"name": "SPEED", "value": "3"}], r)
    table = xo("--output", "table", "script", "outline", "res://scripts/good.gd").stdout
    check("script outline table", "class_name\tXoGood" in table and "@export health: int" in table, table)
    expect_error("script outline missing", ["script", "outline", "res://nope.gd"], "Could not load script")

    r = xo_json("script", "patch", "res://scripts/good.gd", "--old-text", "return str(amount)",
                "--new-text", "return str(amount * 2)")
    check("script patch", r["replacements"] == 1 and r["check"] == "full"
          and "amount * 2" in ed.path("scripts/good.gd").read_text(), r)
    expect_error("script patch ambiguous", ["script", "patch", "res://scripts/good.gd", "--old-text", "amount",
                                            "--new-text", "n"], "use --replace-all")
    r = xo_json("script", "patch", "res://scripts/good.gd", "--old-text", "amount", "--new-text", "n",
                "--replace-all")
    check("script patch --replace-all", r["replacements"] == 3 and "amount" not in ed.path("scripts/good.gd").read_text(), r)

    # script attach / detach, with undo
    r = xo_json("script", "attach", "/Label", "res://scripts/good.gd")
    check("script attach", r == {"node_path": "/Label", "script_path": "res://scripts/good.gd"}, r)
    attached = xo_json("eval", 'EditorInterface.get_edited_scene_root().get_node("Label").get_script().resource_path')
    check("script is on the node", attached.get("result") == "res://scripts/good.gd", attached)
    xo_json("eval", "EditorInterface.get_editor_undo_redo().get_history_undo_redo("
                    "EditorInterface.get_editor_undo_redo().get_object_history_id("
                    "EditorInterface.get_edited_scene_root())).undo()")
    undone = xo_json("eval", 'EditorInterface.get_edited_scene_root().get_node("Label").get_script() == null')
    check("script attach is undoable", undone.get("result") == "true", undone)
    xo_json("script", "attach", "Label", "res://scripts/good.gd")
    r = xo_json("script", "detach", "/Label")
    check("script detach", r == {"node_path": "/Label"}, r)
    expect_error("script detach without a script", ["script", "detach", "/Label"], "Node has no script attached")
    expect_error("script attach missing node", ["script", "attach", "/Nope", "res://scripts/good.gd"],
                 "Could not resolve node path: /Nope")
    expect_error("script attach missing script", ["script", "attach", "/Label", "res://nope.gd"],
                 "Could not load script")

    # file search
    r = xo_json("file", "search", "--ext", "gd")
    paths = [f["path"] for f in r["files"]]
    check("file search by extension", "res://scripts/good.gd" in paths and "res://scripts/bad.gd" in paths
          and all(p.endswith(".gd") for p in paths) and r["truncated"] is False, r)
    r = xo_json("file", "search", "--name", "MAIN*")
    check("file search by name glob", [f["path"] for f in r["files"]] == ["res://main.tscn"]
          and r["files"][0]["type"] == "PackedScene" and r["files"][0]["size"] > 0, r)
    r = xo_json("file", "search", "--type", "Script", "--path", "scripts/")
    check("file search by type and path", sorted(f["path"] for f in r["files"]) ==
          ["res://scripts/bad.gd", "res://scripts/good.gd"], r)
    r = xo_json("file", "search", "--limit", "1")
    check("file search limit", len(r["files"]) == 1 and r["truncated"] is True, r)
    p = xo("--output", "table", "file", "search", "--name", "main.tscn")
    lines = p.stdout.splitlines()
    check("file search table", lines[0] == "path\ttype\tsize" and lines[1].startswith("res://main.tscn\tPackedScene\t"),
          p.stdout)

    # file reimport
    png = local / "pixel.png"
    png.write_bytes(tiny_png())
    xo_json("file", "send", str(png), "res://pixel.png")
    xo_json("file", "scan", "--wait")
    r = xo_json("file", "reimport", "res://pixel.png", "res://data/notes.txt", "res://missing.png")
    # Like Swift, the reply prints only its entries.
    status = {e["path"]: e["status"] for e in r}
    check("file reimport", status == {"res://pixel.png": "requested", "res://data/notes.txt": "not_importable",
                                      "res://missing.png": "missing"}, r)

    # file save needs a file open in the script editor. The test does not open
    # one: EditorInterface.edit_script() obeys the user's editor settings and
    # can start an external editor.
    expect_error("file save of a file that is not open", ["file", "save", "res://scripts/good.gd"],
                 "File is not open in the editor")

    # Over a TCP --connect, send and get move the bytes in the request and
    # the reply, because the local path is on the client machine.
    remote = ["--connect", tcp_endpoint(ed), "--token", TCP_TOKEN]
    blob = bytes(range(256)) * 1000 + b"\x00\r\n\xff"
    (local / "blob.bin").write_bytes(blob)
    r = xo_json(*remote, "file", "send", str(local / "blob.bin"), "res://remote/blob.bin")
    check("file send over TCP", r["godot_path"] == "res://remote/blob.bin" and r["byte_count"] == len(blob)
          and "content" not in r and ed.path("remote/blob.bin").read_bytes() == blob, r)
    check("file send over TCP reports the local path", same_file(r["local_path"], local / "blob.bin"), r)
    r = xo_json(*remote, "file", "get", "res://remote/blob.bin", "back/blob.bin", cwd=str(local))
    check("file get over TCP", r["byte_count"] == len(blob) and "content" not in r
          and (local / "back" / "blob.bin").read_bytes() == blob, r)
    check("file get over TCP reports the local path", same_file(r["local_path"], local / "back" / "blob.bin"), r)
    (local / "empty.txt").write_bytes(b"")
    r = xo_json(*remote, "file", "send", str(local / "empty.txt"), "res://remote/empty.txt")
    check("file send of an empty file over TCP", r["byte_count"] == 0 and ed.path("remote/empty.txt").exists(), r)
    r = xo_json(*remote, "file", "get", "res://remote/empty.txt", str(local / "empty-back.txt"))
    check("file get of an empty file over TCP", r["byte_count"] == 0 and (local / "empty-back.txt").exists(), r)
    expect_error("file get over TCP of a missing file",
                 [*remote, "file", "get", "res://missing.bin", str(local / "m.bin")], "Godot file not found")
    expect_error("file send over TCP of a missing local file",
                 [*remote, "file", "send", str(local / "nope.bin"), "res://x.bin"], "Local source file not found")
    expect_error("file send over TCP outside the project",
                 [*remote, "file", "send", str(local / "blob.bin"), "res://../escape.bin"], "inside the project")
    # The size limit keeps a transfer inside one frame. The CLI checks a send
    # before it connects, and the editor checks a get.
    big = local / "big.bin"
    with open(big, "wb") as f:
        f.truncate(MAX_INLINE + 1)
    expect_error("file send over TCP above the size limit",
                 [*remote, "file", "send", str(big), "res://big.bin"], "too large to transfer inline")
    with open(ed.path("big.bin"), "wb") as f:
        f.truncate(MAX_INLINE + 1)
    expect_error("file get over TCP above the size limit",
                 [*remote, "file", "get", "res://big.bin", str(local / "big-back.bin")], "too large to transfer inline")
    check("a failed get writes no local file", not (local / "big-back.bin").exists())

    # A Unix socket is on this machine, so the editor copies the file itself
    # (it then fails to connect to this socket that does not exist).
    p = xo("--connect", "unix:" + str(ed.work / "none.sock"), "--token", "t", "file", "send", "local.txt",
           "res://x.txt", check=False)
    check("file send over a unix --connect is not inline", p.returncode == 1 and "cannot connect" in p.stderr,
          p.stderr)
finish()
