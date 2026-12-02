"""Shared helpers for the integration tests.

Each test_<group>.py file does:

    from harness import Editor, check, xo, xo_json, finish

    with Editor() as ed:          # copies the fixture, installs the addon, launches a headless editor
        r = xo_json("scene", "tree")
        check("scene tree", r["root_node"]["name"] == "Main", r)
    finish()                      # prints the summary and exits 1 on failures

The editor runs with a private runtime directory (XO_RUNTIME_DIR), so tests
never touch the user's instances, and several test files can run at once.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = (ROOT / os.environ.get("XO_BUILD_DIR", "build")).resolve()
_XO_NAME = "xo.exe" if os.name == "nt" else "xo"
# A multi-config generator (Visual Studio) puts the executable in Debug/ or Release/.
XO = next((p for p in (BUILD / _XO_NAME, BUILD / "Debug" / _XO_NAME, BUILD / "Release" / _XO_NAME) if p.exists()),
          BUILD / _XO_NAME)
FIXTURES = ROOT / "tests" / "fixtures" / "projects"
HEADLESS = os.environ.get("XO_TEST_WINDOWED") != "1"


def _private_config():
    """Gives the tests their own config folder (XO_CONFIG_DIR), so `xo launch` and `xo addon install` do not
    write the path of the test build into the config of the user. The settings of the user are copied
    (the Godot executable), without the stored xo path."""
    if os.environ.get("XO_CONFIG_DIR"):
        return
    if os.name == "nt":
        base = os.environ.get("APPDATA")
    elif sys.platform == "darwin":
        base = os.path.expanduser("~/Library/Application Support")
    else:
        base = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")
    private = Path(tempfile.mkdtemp(prefix="xo-config-"))
    try:
        config = json.loads((Path(base) / "xo" / "config.json").read_text(encoding="utf-8"))
        config.pop("xo_cli", None)
        (private / "config.json").write_text(json.dumps(config), encoding="utf-8")
    except (OSError, TypeError, ValueError, AttributeError):
        pass
    os.environ["XO_CONFIG_DIR"] = str(private)
    import atexit
    atexit.register(shutil.rmtree, private, ignore_errors=True)


_private_config()

failures = []


def xo(*args, check=True, cwd=None, env=None, timeout=180, input=None):
    # xo writes UTF-8 on every system; Windows would decode with its code page.
    proc = subprocess.run([str(XO), *args], capture_output=True, text=True, encoding="utf-8", cwd=cwd, env=env,
                          timeout=timeout, input=input)
    if check and proc.returncode != 0:
        raise AssertionError(f"xo {' '.join(args)} failed ({proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
    return proc


def xo_json(*args, **kw):
    out = xo(*args, **kw).stdout
    try:
        return json.loads(out)
    except json.JSONDecodeError as e:
        raise AssertionError(f"xo {' '.join(args)} printed invalid JSON: {e}\n{out}")


def check(name, condition, detail=""):
    status = "ok  " if condition else "FAIL"
    if detail and not isinstance(detail, str):
        detail = json.dumps(detail, default=lambda v: sorted(v) if isinstance(v, (set, frozenset)) else str(v))
    print(f"[{status}] {name}" + (f" - {detail}" if detail and not condition else ""), flush=True)
    if not condition:
        failures.append(name)


def expect_error(name, args, fragment, code=1):
    """Runs xo, and checks the exit code and that stderr contains `fragment`."""
    p = xo(*args, check=False)
    check(name, p.returncode == code and fragment in p.stderr, f"rc={p.returncode} stderr={p.stderr.strip()}")
    return p


class LineReader:
    """Reads the stdout lines of a process on a thread, so a test can wait
    with a timeout. A plain readline() blocks when the process prints nothing."""

    def __init__(self, proc):
        import queue
        import threading
        self.lines = queue.Queue()
        self.thread = threading.Thread(target=self._run, args=(proc,), daemon=True)
        self.thread.start()

    def _run(self, proc):
        for line in proc.stdout:
            self.lines.put(line)

    def next(self, timeout):
        """The next line, or None after `timeout` seconds."""
        import queue
        try:
            return self.lines.get(timeout=max(0.0, timeout))
        except queue.Empty:
            return None


class Editor:
    """A headless editor on a private copy of a fixture project."""

    def __init__(self, fixture="basic", name=None):
        self.fixture = FIXTURES / fixture
        self.name = name or f"xo-it-{os.getpid()}"
        self.pid = None

    def __enter__(self):
        if not XO.exists():
            sys.exit(f"xo is not built: {XO}")
        self.work = Path(tempfile.mkdtemp(prefix="xo-it-"))
        self.runtime = self.work / "run"
        self.project = self.work / "project"
        shutil.copytree(self.fixture, self.project, ignore=shutil.ignore_patterns(".godot", "addons"))
        os.environ["XO_RUNTIME_DIR"] = str(self.runtime)
        os.environ["XO_APP"] = self.name
        xo_json("addon", "install", "--path", str(self.project))
        args = ["launch", "--path", str(self.project), "--name", self.name, "--wait-timeout", "180"]
        if HEADLESS:
            args.append("--headless")
        started = time.time()
        info = xo_json(*args)
        self.pid = info["processIdentifier"]
        print(f"       editor ready in {time.time() - started:.1f} s (Godot {info['godot_version']})", flush=True)
        self.wait_ready()
        return self

    def wait_ready(self, timeout=60):
        """Waits until the first import finishes."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            state = xo_json("editor", "state")
            if state.get("readiness") != "importing":
                return state
            time.sleep(0.2)
        raise AssertionError("the editor is still importing")

    def path(self, rel):
        return self.project / rel

    def __exit__(self, exc_type, exc, tb):
        try:
            if exc_type is not None:
                failures.append(f"exception: {exc}")
                import traceback
                traceback.print_exception(exc_type, exc, tb)
            if self.pid:
                # A game that a failed test left running (maybe at a
                # breakpoint) must not live on after the editor.
                xo("project", "stop", check=False, timeout=30)
                xo("editor", "quit", "--discard", check=False, timeout=30)
                deadline = time.time() + 20
                while time.time() < deadline and (self.runtime / f"{self.name}.json").exists():
                    time.sleep(0.2)
                try:
                    os.kill(self.pid, 9)
                except OSError:
                    pass
            if failures:
                log = self.runtime / f"{self.name}.log"
                if log.exists():
                    print("---- editor log ----")
                    print(log.read_text()[-6000:])
        finally:
            shutil.rmtree(self.work, ignore_errors=True)
        return True  # the exception is recorded as a failure


def tcp_endpoint(ed, timeout=20):
    """The TCP port that the editor printed when XO_TCP_LISTEN asked for port 0."""
    log = ed.runtime / f"{ed.name}.log"
    deadline = time.time() + timeout
    while time.time() < deadline:
        m = re.search(r"xo: TCP listener on ([\d.]+:\d+)", log.read_text() if log.exists() else "")
        if m:
            return m.group(1)
        time.sleep(0.2)
    raise AssertionError("the editor did not print its TCP port")


def finish():
    print(f"\n{'FAILED' if failures else 'PASSED'}: {len(failures)} failure(s)")
    sys.exit(1 if failures else 0)
