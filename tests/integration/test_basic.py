#!/usr/bin/env python3
"""End-to-end test: xo CLI + xo extension + a real Godot editor.

It copies the fixture project and uses a private runtime directory, so it
never touches the user's running instances. Needs XO_GODOT (or another way for
xo to find Godot 4.4+) and a built tree (default: ./build).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_basic.py
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
from harness import XO  # noqa: E402  (finds build/xo or build/<config>/xo.exe)
FIXTURE = ROOT / "tests" / "fixtures" / "projects" / "basic"
HEADLESS = os.environ.get("XO_TEST_WINDOWED") != "1"

failures = []


def xo(*args, check=True, cwd=None, env=None, timeout=180):
    proc = subprocess.run([str(XO), *args], capture_output=True, text=True, encoding="utf-8", cwd=cwd, env=env, timeout=timeout)
    if check and proc.returncode != 0:
        raise AssertionError(f"xo {' '.join(args)} failed ({proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
    return proc


def xo_json(*args, **kw):
    return json.loads(xo(*args, **kw).stdout)


def check(name, condition, detail=""):
    status = "ok  " if condition else "FAIL"
    print(f"[{status}] {name}" + (f" - {detail}" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def main():
    if not XO.exists():
        sys.exit(f"xo is not built: {XO}")
    work = Path(tempfile.mkdtemp(prefix="xo-it-"))
    runtime = work / "run"
    project = work / "project"
    shutil.copytree(FIXTURE, project, ignore=shutil.ignore_patterns(".godot", "addons"))
    os.environ["XO_RUNTIME_DIR"] = str(runtime)
    name = "xo-it"
    pid = None
    try:
        status = xo_json("addon", "install", "--path", str(project))
        check("addon install", status["installed"] and status["up_to_date"], json.dumps(status))

        launch_args = ["launch", "--path", str(project), "--name", name, "--wait-timeout", "180"]
        if HEADLESS:
            launch_args.append("--headless")
        started = time.time()
        info = xo_json(*launch_args)
        pid = info["processIdentifier"]
        check("launch", info["name"] == name, json.dumps(info))
        print(f"       editor ready in {time.time() - started:.1f} s (Godot {info['godot_version']})")
        check("launch reports headless flag", info["headless"] == HEADLESS)

        instances = xo_json("list")
        check("list shows the instance", [i["name"] for i in instances] == [name], json.dumps(instances))

        check("ping by name", xo_json("ping", name)["processIdentifier"] == pid)
        check("ping from project directory", xo_json("ping", cwd=str(project))["name"] == name)

        table = xo("--output", "table", "ping").stdout.splitlines()
        check("table output", table[0].startswith("name\t") and table[0].split("\t")[1] == name, table[0])

        state = xo_json("editor", "state")
        check("editor state", state["project_name"] == "xo basic fixture" and state["readiness"] in ("ready", "importing"),
              json.dumps(state))

        r = xo_json("eval", "6 * 7")
        check("eval expression", r.get("result") == "42" and r.get("result_type") == "int", json.dumps(r))

        r = xo_json("eval", "1 + 1\nreturn 5")
        check("eval with more lines runs every line", r.get("result") == "5",
              json.dumps(r))
        r = xo_json("eval", "(1 +\n 2)")
        check("an expression on more lines", r.get("result") == "3", json.dumps(r))

        r = xo_json("eval", 'print("xo-it-marker")')
        capture = r.get("output_capture") != "unavailable"
        check("eval statement", "result" not in r, json.dumps(r))
        if capture:
            check("eval captures print output", r["output"] == ["xo-it-marker"], json.dumps(r))
        else:
            print("[skip] eval output capture (needs Godot 4.5+)")

        script = work / "await.gd"
        script.write_text("func _run():\n\tawait EditorInterface.get_base_control().get_tree().process_frame\n\treturn 'done'\n")
        r = xo_json("eval", "--file", str(script))
        check("eval with await", r.get("result") == "done", json.dumps(r))

        p = xo("eval", "this is not gdscript", check=False)
        check("eval compile error exits 1", p.returncode == 1 and "Could not compile" in p.stderr, p.stderr)

        p = xo("--app", "no-such-instance", "ping", check=False)
        check("unknown instance exits 1", p.returncode == 1 and "not found" in p.stderr, p.stderr)

        p = xo("call", "noSuchMethod", check=False)
        check("unknown method exits 1", p.returncode == 1 and "unknown method" in p.stderr, p.stderr)

        # A wrong token must be rejected.
        desc = json.loads((runtime / f"{name}.json").read_text())
        p = xo("--connect", desc["endpoint"], "--token", "0" * 64, "ping", check=False)
        check("wrong token rejected", p.returncode == 1 and "rejected the token" in p.stderr, p.stderr)
        p = xo("--connect", desc["endpoint"], "--token", desc["token"], "ping", check=False)
        check("right token over --connect", p.returncode == 0, p.stderr)

        again = xo("launch", "--path", str(project))
        check("second launch reuses the instance", json.loads(again.stdout)["name"] == name, again.stderr)

        # The editor puts back its descriptor and socket if something deletes them
        # (macOS can empty ~/Library/Caches). It checks every 5 seconds.
        (runtime / f"{name}.json").unlink()
        (runtime / f"{name}.sock").unlink()
        deadline = time.time() + 30
        while time.time() < deadline and not ((runtime / f"{name}.json").exists() and (runtime / f"{name}.sock").exists()):
            time.sleep(0.2)
        check("descriptor and socket come back", (runtime / f"{name}.json").exists() and (runtime / f"{name}.sock").exists())
        p = xo("ping", name, check=False)
        check("ping after the files come back", p.returncode == 0, p.stderr)

        doctor = xo("doctor", "--path", str(project), check=False)
        check("doctor passes", doctor.returncode == 0, doctor.stdout + doctor.stderr)

        quit_result = xo_json("editor", "quit", "--discard")
        check("editor quit", quit_result == {"quitting": True, "saved": False}, json.dumps(quit_result))
        deadline = time.time() + 30
        while time.time() < deadline and (runtime / f"{name}.json").exists():
            time.sleep(0.2)
        check("descriptor removed after quit", not (runtime / f"{name}.json").exists())
        check("socket removed after quit", not (runtime / f"{name}.sock").exists())
        check("list is empty after quit", xo_json("list") == [])
        pid = None

        # A crash leaves the files. The next reader sees the free lock and deletes them.
        info = xo_json(*launch_args)
        pid = info["processIdentifier"]
        os.kill(pid, 9)
        deadline = time.time() + 30
        while time.time() < deadline and xo_json("list") != []:
            time.sleep(0.2)
        check("list is empty after a crash", xo_json("list") == [])
        leftovers = sorted(f.name for f in runtime.iterdir() if f.suffix in (".json", ".sock", ".lock"))
        check("files removed after a crash", leftovers == [], json.dumps(leftovers))
        p = xo("ping", name, check=False)
        check("ping after a crash says not found", p.returncode == 1 and "not found" in p.stderr, p.stderr)
        pid = None
    finally:
        if pid:
            try:
                os.kill(pid, 9)
            except OSError:
                pass
        if failures:
            log = runtime / f"{name}.log"
            if log.exists():
                print("---- editor log ----")
                print(log.read_text()[-4000:])
        shutil.rmtree(work, ignore_errors=True)

    print(f"\n{'FAILED' if failures else 'PASSED'}: {len(failures)} failure(s)")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
