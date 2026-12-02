#!/usr/bin/env python3
"""Phase 2: project run/stop, game automation, the debugger, and the test runner.

The editor runs headless, so it starts a headless game. The game loads the
same xo library, and its agent answers the `game *` requests."""

import json
import os
import secrets
import socket
import struct
import threading
import time

from harness import HEADLESS, Editor, check, expect_error, finish, tcp_endpoint, xo, xo_json


def wait_for(fn, timeout=10.0, interval=0.2):
    """Calls fn until it returns a true value, or until the timeout."""
    deadline = time.time() + timeout
    value = None
    while time.time() < deadline:
        value = fn()
        if value:
            return value
        time.sleep(interval)
    return value


# Windows: the topic client needs a TCP listener (see TopicClient). Port 0
# picks a free port.
TCP_TOKEN = secrets.token_hex(32)
if not hasattr(socket, "AF_UNIX"):
    os.environ["XO_TCP_LISTEN"] = "127.0.0.1:0"
    os.environ["XO_TCP_TOKEN"] = TCP_TOKEN


def game_eval(expr, *args):
    return xo_json("game", "eval", expr, *args)


class TopicClient:
    """Subscribes to one notification topic and keeps what arrives."""

    def __init__(self, ed, topic):
        desc = json.loads((ed.runtime / f"{ed.name}.json").read_text())
        if hasattr(socket, "AF_UNIX"):
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.sock.connect(desc["endpoint"][len("unix:"):])
            token = desc["token"]
        else:
            # Python has no AF_UNIX on Windows, so use the TCP listener.
            host, port = tcp_endpoint(ed).rsplit(":", 1)
            self.sock = socket.create_connection((host, int(port)))
            token = TCP_TOKEN
        self.sock.settimeout(1.0)
        self.items = []
        self.lock = threading.Lock()
        self._call(1, "hello", {"token": token, "client": "xo-test", "protocol_version": 1})
        self._call(2, "subscribe", {"topic": topic})
        self.running = True
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _send(self, message):
        body = json.dumps(message).encode()
        self.sock.sendall(struct.pack("<I", len(body)) + body)

    def _read(self):
        header = b""
        while len(header) < 4:
            chunk = self.sock.recv(4 - len(header))
            if not chunk:
                raise EOFError
            header += chunk
        (size,) = struct.unpack("<I", header)
        body = b""
        while len(body) < size:
            chunk = self.sock.recv(size - len(body))
            if not chunk:
                raise EOFError
            body += chunk
        return json.loads(body)

    def _call(self, rid, method, params):
        self._send({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})
        while True:
            message = self._read()
            if message.get("id") == rid:
                if "error" in message:
                    raise AssertionError(f"{method} failed: {message['error']}")
                return message["result"]

    def _run(self):
        while self.running:
            try:
                message = self._read()
            except socket.timeout:
                continue
            except (EOFError, OSError):
                return
            if "id" not in message:
                with self.lock:
                    self.items.append(message.get("params", {}))

    def states(self):
        with self.lock:
            return [item.get("state") for item in self.items]

    def close(self):
        self.running = False
        self.sock.close()


with Editor(fixture="game") as ed:
    # Godot 4.5+ has the Logger API; 4.4 reads the Output panel.
    LOGGER = xo_json("eval", "1").get("output_capture") != "unavailable"
    # -- before the game runs
    r = xo_json("project", "destination", "list")
    check("one destination: the local editor", [d["id"] for d in r] == ["editor"] and r[0]["selected"], r)
    check("editor state before run", xo_json("editor", "state").get("game_automation") == "stopped")
    r = xo_json("game", "status")
    check("game status before run is stopped", r["state"] == "stopped", r)
    expect_error("game tree without a game", ["game", "tree"], "No game is running")
    expect_error("run an unknown scene", ["project", "run", "--scene", "res://nope.tscn"],
                 "Scene file does not exist: res://nope.tscn")
    expect_error("run on an unknown destination", ["project", "run", "--destination", "phone"],
                 "Unknown destination: phone")

    topic = TopicClient(ed, "game_status")
    check("the topic sends the current state on subscribe", wait_for(lambda: "stopped" in topic.states(), 5),
          topic.states())

    # -- run
    r = xo_json("project", "run", "--wait")
    check("project run", r["scene_path"] == "res://main.tscn" and r["is_playing"] and r["destination"]["id"] == "editor", r)
    r = xo_json("game", "status")
    check("game status is live", r["state"] == "live" and r["helper_protocol"] == 1 and r["pid"] > 0
          and r["session_id"] == "debug-0" and isinstance(r.get("frame"), int), r)
    game_pid = r["pid"]
    r = xo_json("editor", "state")
    check("editor state while the game runs", r["is_playing"] and r["game_automation"] == "live"
          and r["game_capture_ready"] is (not HEADLESS), r)
    shot_file = ed.work / "shots" / "game.png"
    if HEADLESS:
        expect_error("no game screenshot in a headless editor",
                     ["editor", "screenshot", "--source", "game", str(shot_file)], "not available in a headless editor")
    else:
        p = xo("editor", "screenshot", "--source", "game", str(shot_file), check=False)
        shot = json.loads(p.stdout) if p.returncode == 0 else {}
        check("game screenshot", shot.get("source") == "game" and shot["shots"][0]["width"] > 0
              and shot_file.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n", p.stdout + p.stderr)
    check("the topic sends live", wait_for(lambda: "live" in topic.states(), 5), topic.states())

    # -- game frame stepping (S6)
    fr_status = xo_json("game", "frame", "status")
    check("game frame status",
          fr_status["action"] == "status" and fr_status["suspended_after"] is False, fr_status)
    fr_sus = xo_json("game", "frame", "suspend")
    check("game frame suspend",
          fr_sus["action"] == "suspend" and fr_sus["verified"] is True and fr_sus["suspended_after"] is True, fr_sus)
    if HEADLESS:
        expect_error("game frame next in headless editor", ["game", "frame", "next"], "headless")
    else:
        fr_next = xo_json("game", "frame", "next")
        check("game frame next advances 1 tick",
              fr_next["action"] == "next"
              and fr_next["verified"] is True
              and fr_next["ticks_advanced"] == 1
              and fr_next["suspended_after"] is True, fr_next)
    fr_res = xo_json("game", "frame", "resume")
    check("game frame resume",
          fr_res["action"] == "resume" and fr_res["verified"] is True and fr_res["suspended_after"] is False, fr_res)
    # Suspended detection must stay accurate even when SceneTree.paused is true (#4).
    game_eval("tree.paused = true")
    fr_paused_sus = xo_json("game", "frame", "suspend")
    check("game frame suspend while paused",
          fr_paused_sus["verified"] is True and fr_paused_sus["suspended_after"] is True, fr_paused_sus)
    fr_paused_res = xo_json("game", "frame", "resume")
    check("game frame resume while paused",
          fr_paused_res["verified"] is True and fr_paused_res["suspended_after"] is False, fr_paused_res)
    game_eval("tree.paused = false")

    # -- inspection
    r = xo_json("game", "tree", "--depth", "2")
    paths = [n["path"] for n in r["nodes"]]
    check("game tree", r["root"] == "/root" and "/root/Main/StartButton" in paths and not r["truncated"], paths)
    main = next(n for n in r["nodes"] if n["path"] == "/root/Main")
    check("game tree entry", main["script"] == "res://main.gd" and main["scene_file"] == "res://main.tscn"
          and main["class"] == "Node2D" and main["visible"] is True and main["child_count"] == 2, main)
    r = xo_json("game", "tree", "--depth", "1")
    check("game tree depth 1 is truncated", r["truncated"] and all(n["depth"] <= 1 for n in r["nodes"]), r)
    r = xo_json("game", "node", "/root/Main", "--props")
    names = [p["name"] for p in r["properties"]]
    check("game node", "players" in r["groups"] and "process_mode" in names and r["node"]["name"] == "Main", r)
    r = xo_json("game", "node", "Main/Score")
    check("game node with a relative path", r["node"]["path"] == "/root/Main/Score" and r["properties"] == [], r)
    expect_error("game node that does not exist", ["game", "node", "/root/Nope"],
                 "node not found in the running game: /root/Nope")
    r = xo_json("game", "ui", "list")
    button = next((c for c in r["controls"] if c["path"] == "/root/Main/StartButton"), None)
    check("game ui list", button is not None and button["text"] == "Start" and button["center"] == {"x": 150.0, "y": 70.0}
          and button["mouse_filter"] == "stop", r)
    r = xo_json("game", "actions", "--all")
    check("game actions --all", any(a["name"] == "jump" for a in r["actions"]), r)
    r = xo_json("game", "perf", "--monitor", "time_fps", "object_node_count", "nope")
    check("game perf", [m["name"] for m in r["monitors"]] == ["time_fps", "object_node_count"]
          and r["unknown"] == ["nope"] and r["source"] == "game", r)
    r = xo_json("game", "perf", "--editor", "--monitor", "object_count")
    check("game perf --editor", r["source"] == "editor" and r["monitors"][0]["value"] > 0, r)

    # -- eval
    r = game_eval("1 + 2")
    check("game eval expression", r["result"] == "3" and r["result_type"] == "int" and r["mode"] == "expression", r)
    r = game_eval('print("hello from the game")')
    check("game eval statement runs as a script", r["mode"] == "script" and r["output"] == ["hello from the game"], r)
    r = game_eval("1 + 1\nreturn 5")
    check("a game eval with more lines runs every line", r["result"] == "5" and r["mode"] == "script", r)
    r = game_eval('root.get_node("Main").get_class()')
    check("game eval sees root", r["result"] == '"Node2D"', r)
    script = ed.work / "await.gd"
    script.write_text("await tree.process_frame\nawait tree.process_frame\nreturn 7\n")
    r = xo_json("game", "eval", "--file", str(script))
    check("game eval awaits", r["result"] == "7" and r["awaited"] is True, r)
    r = xo_json("game", "eval", "--timeout", "0", "--file", str(script))
    check("game eval --timeout 0 uses the default", r["result"] == "7" and r["awaited"] is True, r)
    expect_error("game eval with a parse error", ["game", "eval", "1 +"], "GDScript error in the evaluated code")
    r = xo_json("game", "status")
    check("a parse error does not stop the game", r["state"] == "live", r)
    r = game_eval('push_error("xo game error")')
    check("game eval returns game errors", any("xo game error" in e for e in r["errors"]), r)

    # -- input
    xo_json("game", "input", "mouse", "button", "left", "--at", "150,70")
    check("a click presses the button", wait_for(lambda: game_eval('root.get_node("Main").started')["result"] == "true", 3))
    before = int(game_eval('root.get_node("Main").jumps')["result"])
    r = xo_json("game", "input", "action", "jump")
    check("game input action", r["delivered"] == 2 and r["end_frame"] > r["start_frame"] and r["warnings"] == [], r)
    xo_json("game", "input", "key", "Space")
    after = int(game_eval('root.get_node("Main").jumps')["result"])
    check("the action and the key count as jumps", after == before + 2, (before, after))
    r = xo_json("game", "input", "sequence", "--json",
                '[{"frame":0,"action":"jump","tap":true},{"frame":5,"key":"Space","tap":true}]', "--wait-frames", "2")
    check("game input sequence", r["delivered"] == 4 and r["end_frame"] - r["start_frame"] >= 7, r)
    check("the sequence counts as jumps", int(game_eval('root.get_node("Main").jumps')["result"]) == after + 2)
    taps = json.dumps([{"frame": 0, "key": "Right", "tap": True}] * 40)
    r = xo_json("game", "input", "sequence", "--json", taps)
    check("taps of one key take two frames each", r["delivered"] == 80 and r["end_frame"] - r["start_frame"] == 79, r)
    r = xo_json("game", "input", "key", "NotAKey")
    check("an unknown key is a warning", r["delivered"] == 0 and "unknown key 'NotAKey'" in r["warnings"][0], r)
    r = xo_json("game", "input", "mouse", "move", "--by", "-5,3")
    check("a relative mouse move", r["delivered"] == 1, r)

    # -- console and errors
    r = xo_json("game", "console", "--limit", "200")
    messages = [e["message"] for e in r]
    check("game console has the game output", "game ready" in messages and "start pressed" in messages
          and all(e["source"] == "game" for e in r), messages)
    r = xo_json("debug", "errors")
    check("debug errors has the game error",
          isinstance(r, dict)
          and r.get("total_errors", 0) >= 1
          and any("xo game error" in e["message"] and e.get("source") == "game" for e in r["errors"]), r)
    err_table = xo("--output", "table", "debug", "errors").stdout
    check("debug errors table prints summary line", "Total:" in err_table and "error(s)" in err_table, err_table)
    r = xo_json("debug", "console", "--session", "debug-0", "--limit", "5")
    check("debug console with a session", len(r) <= 5, r)
    # Clearing the Output log also clears the game output that xo keeps
    # (on 4.4 it is kept apart from the Output panel).
    xo("editor", "clear", "--errors")
    r = xo_json("debug", "errors")
    check("editor clear --errors removes the game error",
          not any("xo game error" in e["message"] for e in r["errors"]), r)
    check("editor clear --errors keeps the game output",
          "game ready" in [e["message"] for e in xo_json("game", "console", "--limit", "200")])
    xo("editor", "clear")
    check("editor clear removes the game output", xo_json("game", "console", "--limit", "200") == [])

    # -- sessions
    r = xo_json("debug", "session", "list")
    check("one debug session", len(r) == 1 and r[0]["state"] == "running" and r[0]["pid"] == game_pid, r)
    r = xo_json("debug", "session", "select", str(game_pid))
    check("select a session by pid", r["session_id"] == "debug-0", r)
    r = xo_json("debug", "status")
    check("debug status", r["state"] == "running" and not r["paused"], r)
    expect_error("an unknown session", ["debug", "status", "--session", "debug-9"], "Unknown debug session: debug-9")
    expect_error("step when not paused", ["debug", "step"], "is not paused")

    # -- breakpoints
    r = xo_json("debug", "breakpoint", "set", "res://main.gd", "27")
    check("breakpoint set", r == {"script_path": "res://main.gd", "line": 27, "enabled": True}, r)
    xo_json("debug", "breakpoint", "set", "res://main.gd", "17", "--disabled")
    r = xo_json("debug", "breakpoint", "list")
    check("breakpoint list", r == [{"script_path": "res://main.gd", "line": 17, "enabled": False},
                                   {"script_path": "res://main.gd", "line": 27, "enabled": True}], r)
    expect_error("breakpoint on a missing script", ["debug", "breakpoint", "set", "res://nope.gd", "3"],
                 "Script file does not exist: res://nope.gd")
    expect_error("breakpoint on line 0", ["debug", "breakpoint", "set", "res://main.gd", "0"],
                 "line must be 1 or greater")

    # Calling add() hits the breakpoint: the eval cannot finish.
    p = xo("game", "eval", 'root.get_node("Main").add(2, 3)', "--timeout", "20", check=False)
    check("an eval that hits a breakpoint fails at once", p.returncode == 1 and "paused at a breakpoint" in p.stderr,
          p.stderr)
    r = xo_json("game", "status")
    check("game status at-break", r["state"] == "at-break" and r["paused"], r)
    frames = xo_json("debug", "stack")
    check("debug stack", frames and frames[0]["location"] == {"file": "res://main.gd", "function": "add", "line": 27},
          frames)
    r = xo_json("call", "debugStack", "{}")
    check("debugStack has the thread", r["session_id"] == "debug-0" and len(r["threads"]) == 1
          and r["thread_id"] == r["threads"][0]["id"] and r["threads"][0]["error"] == "Breakpoint", r)
    r = xo_json("debug", "frame", "vars")
    values = {v["name"]: v["value"] for v in r}
    check("debug frame vars", values.get("a") == "2" and values.get("b") == "3" and "self" in values
          and values.get("started") == "true", values)
    r = xo_json("debug", "eval", "a * 10")
    check("debug eval", r["evaluation"]["value"] == "20" and r["command"] == "eval", r)
    r = xo_json("debug", "frame", "vars")
    check("the eval result is in frame vars", any(v["kind"] == "evaluated" and v["value"] == "20" for v in r), r)
    r = xo_json("debug", "step")
    check("debug step", r["session"]["current_frame"]["line"] == 28 and r["session"]["paused"], r)
    values = {v["name"]: v["value"] for v in xo_json("debug", "frame", "vars")}
    check("frame vars after the step", values.get("total") == "5", values)
    r = xo_json("debug", "frame", "vars", "--frame", "1")
    check("frame vars of frame 1", isinstance(r, list), r)
    expect_error("frame vars of a frame that does not exist", ["debug", "frame", "vars", "--frame", "9"],
                 "Unknown stack frame: 9")
    r = xo_json("debug", "resume")
    check("debug resume", r["session"]["state"] == "running" and not r["session"]["paused"], r)
    check("the game is live again", wait_for(lambda: xo_json("game", "status")["state"] == "live", 5))
    r = xo_json("debug", "breakpoint", "clear", "res://main.gd", "27")
    check("breakpoint clear", r["enabled"] is False, r)
    xo_json("debug", "breakpoint", "clear", "res://main.gd", "17")
    check("no breakpoints left", xo_json("debug", "breakpoint", "list") == [])

    r = xo_json("debug", "pause")
    check("debug pause", r["session"]["paused"] and r["session"]["state"] == "paused", r)
    # The game stops between frames, where no script runs, so there is no stack.
    started = time.time()
    frames = xo_json("debug", "stack")
    check("a pause between frames has no stack, and does not wait for one", frames == [] and time.time() - started < 1.5,
          frames)
    p = xo("game", "input", "action", "jump", check=False)
    check("frame-timed input fails at a break", p.returncode == 1 and "paused at a breakpoint" in p.stderr, p.stderr)
    xo_json("debug", "resume")

    # -- stop
    r = xo_json("project", "stop")
    check("project stop", r == {"stopped": True}, r)
    check("the game stops", wait_for(lambda: xo_json("game", "status")["state"] == "stopped", 10))
    check("project stop when nothing runs", xo_json("project", "stop") == {"stopped": False})
    if not HEADLESS:
        r = xo_json("editor", "screenshot", "--source", "game", "--allow-stale", str(shot_file))
        check("a stale game screenshot after the stop", r.get("stale") is True and r["stale_age_ms"] >= 0, r)
        expect_error("no stale shot without --allow-stale",
                     ["editor", "screenshot", "--source", "game", str(shot_file)], "No game is running")
    check("the topic sends stopped after live",
          wait_for(lambda: "stopped" in topic.states()[topic.states().index("live"):], 5), topic.states())
    topic.close()
    r = xo_json("debug", "session", "list")
    check("the stopped session stays in the list", len(r) == 1 and r[0]["state"] == "stopped", r)

    # -- debug run
    r = xo_json("debug", "run", "--name", "second")
    check("debug run returns the session", r.get("session", {}).get("name") == "second"
          and r["session"]["state"] == "running" and r["session"]["scene_path"] == "res://main.tscn", r)
    r = xo_json("debug", "stop")
    check("debug stop", r["command"] == "stop" and r["accepted"], r)
    check("debug stop stops the game", wait_for(lambda: xo_json("game", "status")["state"] == "stopped", 10))

    # -- tests
    r = xo_json("test", "list")
    suites = {s["path"]: s for s in r["suites"]}
    check("test list", set(suites) == {"res://tests/test_broken.gd", "res://tests/test_calc.gd",
                                       "res://tests/test_node.gd"}, r)
    check("test list: tests and class_name",
          suites["res://tests/test_calc.gd"]["tests"] == ["test_double", "test_fails", "test_message", "test_error",
                                                        "test_await", "test_slow"]
          and suites["res://tests/test_node.gd"].get("class_name") == "NodeSuite", suites)
    check("test list: the broken suite", "does not compile" in suites["res://tests/test_broken.gd"].get("setup_error", ""))
    r = xo_json("test", "list", "--suite", "NodeSuite")
    check("test list by class_name", [s["path"] for s in r["suites"]] == ["res://tests/test_node.gd"], r)
    r = xo_json("test", "list", "--suite", "test_calc", "NodeSuite")
    check("test list by a path and a class_name", [s["path"] for s in r["suites"]]
          == ["res://tests/test_calc.gd", "res://tests/test_node.gd"], r)

    p = xo("test", "run", "--per-test-timeout", "1", check=False)
    r = json.loads(p.stdout)
    check("test run exits 40", p.returncode == 40, p.returncode)
    check("test run summary", r["summary"] == {"total": 7, "passed": 3, "failed": 2, "errors": 2, "timed_out": 1,
                                               "skipped": 0} and r["status"] == "error", r["summary"])
    problems = {pr["name"]: pr for pr in r["problems"]}
    check("test run problems", set(problems) == {"test_fails", "test_message", "test_error", "test_slow"}, problems)
    check("a test that returns false", problems["test_fails"]["message"] == "returned false")
    check("a test that returns a String", problems["test_message"]["message"] == "expected 5, got 4")
    check("a test that logs an error", problems["test_error"]["status"] == "error"
          and "boom from test" in problems["test_error"]["message"], problems["test_error"])
    if LOGGER:
        check("the error has the script location",
              "res://tests/test_calc.gd:23 @ test_error()" in problems["test_error"]["message"], problems["test_error"])
    else:
        print("[skip] the error has the script location (needs Godot 4.5+: 4.4 gives the C++ location)")
    check("a test that times out", problems["test_slow"]["status"] == "timeout"
          and problems["test_slow"]["message"] == "did not finish within 1000 ms", problems["test_slow"])
    check("setup errors", r["setup_errors"] == ["res://tests/test_broken.gd: script does not compile "
                                                "(see `xo script check res://tests/test_broken.gd`)"], r["setup_errors"])
    run_id = r["run_id"]
    r = xo_json("test", "last", "--full")
    check("test last", r["run_id"] == run_id and len(r["suites"]) == 3, r.get("run_id"))

    p = xo("test", "run", "--suite", "NodeSuite", "--full", check=False)
    r = json.loads(p.stdout)
    node_test = r["suites"][0]["tests"][0]
    check("a Node suite runs in the tree", p.returncode == 0 and r["status"] == "passed"
          and node_test["output"] == ["node suite in tree: true"], r)
    r = xo_json("test", "run", "--suite", "test_calc", "NodeSuite", "--test", "test_double", "test_in_tree")
    check("test run by a path and a class_name", r["summary"]["total"] == 2 and r["summary"]["passed"] == 2,
          r["summary"])
    r = xo_json("test", "run", "--suite", "test_calc", "--test", "test_d*", "test_await")
    check("test run --test", r["summary"]["total"] == 2 and r["summary"]["passed"] == 2, r["summary"])
    p = xo("test", "run", "--suite", "test_calc", "--exclude", "test_slow", "test_fails", "test_message", "test_error",
           check=False)
    check("test run --exclude", p.returncode == 0 and json.loads(p.stdout)["summary"]["total"] == 2, p.stdout)
    p = xo("--output", "table", "test", "run", "--suite", "test_calc", "--per-test-timeout", "1", check=False)
    check("test run table output", p.returncode == 40 and "test_fails\tfailed\treturned false" in p.stdout, p.stdout)

finish()
