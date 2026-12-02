#!/usr/bin/env python3
"""Integration tests for `xo mcp`, `xo js`, and `xo api` against a real Godot editor."""

import base64
import json
import os
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

from harness import BUILD, FIXTURES, HEADLESS, XO, LineReader, check, finish, xo, xo_json


class McpClient:
    def __init__(self, extra_args=None, env=None):
        cmd = [str(XO), "mcp"] + (extra_args or [])
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            bufsize=1,
            env=env,
        )
        self.reader = LineReader(self.proc)
        self.next_id = 1

    def request(self, method, params=None, timeout=60):
        rid = self.next_id
        self.next_id += 1
        msg = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            msg["params"] = params
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()
        line = self.reader.next(timeout)
        if line is None:
            raise AssertionError(f"MCP server timed out replying to {method}")
        reply = json.loads(line)
        if reply.get("id") != rid:
            raise AssertionError(f"Unexpected MCP reply id: {reply}")
        return reply

    def notify(self, method, params=None):
        msg = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()

    def close(self):
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        try:
            self.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=5)


def launch_editor(runtime_dir, project_dir, name, env):
    args = ["launch", "--path", str(project_dir), "--name", name, "--wait-timeout", "180"]
    if HEADLESS:
        args.append("--headless")
    info = xo_json(*args, env=env)
    deadline = time.time() + 60
    while time.time() < deadline:
        st = xo_json("editor", "state", "--app", name, env=env)
        if st.get("readiness") != "importing":
            return info
        time.sleep(0.2)
    raise AssertionError("editor stayed importing")


def stop_editor(runtime_dir, name, pid, env):
    xo("project", "stop", "--app", name, check=False, env=env, timeout=30)
    xo("editor", "quit", "--discard", "--app", name, check=False, env=env, timeout=30)
    deadline = time.time() + 20
    while time.time() < deadline and (runtime_dir / f"{name}.json").exists():
        time.sleep(0.2)
    if pid:
        try:
            os.kill(pid, 9)
        except OSError:
            pass


def main():
    work = Path(tempfile.mkdtemp(prefix="xo-mcp-it-"))
    runtime = work / "run"
    runtime.mkdir()
    project = work / "project"
    shutil.copytree(FIXTURES / "basic", project, ignore=shutil.ignore_patterns(".godot", "addons"))

    env = os.environ.copy()
    env["XO_RUNTIME_DIR"] = str(runtime)
    env.pop("XO_APP", None)
    env.pop("XO_CONNECT", None)

    name = f"xo-mcp-{os.getpid()}"
    pid = None
    mcp = None
    try:
        # 1. Start xo mcp BEFORE Godot is running.
        mcp = McpClient(env=env)
        init = mcp.request("initialize", {"protocolVersion": "2025-06-18"})
        check("mcp initialize", init["result"]["protocolVersion"] == "2025-06-18", init)
        check("mcp instructions present", "xo_search" in init["result"].get("instructions", ""))
        mcp.notify("notifications/initialized")

        tools = mcp.request("tools/list")["result"]["tools"]
        check("mcp tools/list 3 tools", [t["name"] for t in tools] == ["xo_search", "xo_inspect", "xo_execute"], tools)

        # Discovery works without Godot running.
        s = mcp.request("tools/call", {"name": "xo_search", "arguments": {"query": "scene tree"}})["result"]
        check("mcp xo_search works offline", not s["isError"] and s["structuredContent"]["total_matches"] >= 1, s)

        d = mcp.request(
            "tools/call",
            {"name": "xo_search", "arguments": {"action": "describe_tool", "names": ["xo_node_create", "xo_batch"]}},
        )["result"]
        check("mcp describe_tool batch", not d["isError"] and len(d["structuredContent"]["tools"]) == 2, d)

        ns = mcp.request(
            "tools/call", {"name": "xo_search", "arguments": {"action": "describe_namespace", "namespace": "xo.scene"}}
        )["result"]
        check("mcp describe_namespace", not ns["isError"] and ns["structuredContent"]["namespace"] == "xo.scene", ns)

        inst_empty = mcp.request(
            "tools/call", {"name": "xo_inspect", "arguments": {"code": "return await tools.xo_list_instances();"}}
        )["result"]
        check(
            "mcp xo_list_instances empty before launch",
            not inst_empty["isError"] and inst_empty["structuredContent"]["return_value"]["instances"] == [],
            inst_empty,
        )

        no_inst = mcp.request(
            "tools/call", {"name": "xo_inspect", "arguments": {"code": "return await tools.xo_editor_state();"}}
        )["result"]
        check(
            "mcp xo_inspect before Godot returns no_instance:",
            no_inst["isError"] and no_inst["content"][0]["text"].startswith("no_instance:"),
            no_inst,
        )

        # 2. Install addon and launch Godot while the SAME xo mcp server stays alive.
        xo_json("addon", "install", "--path", str(project), env=env)
        info = launch_editor(runtime, project, name, env)
        pid = info["processIdentifier"]

        insp = mcp.request(
            "tools/call",
            {
                "name": "xo_inspect",
                "arguments": {
                    "code": """
                        const st = await tools.xo_editor_state();
                        const tree = await tools.xo_scene_tree({});
                        return { godot: st.godot_version, root: tree.root_node.name };
                    """
                },
            },
        )["result"]
        check(
            "mcp xo_inspect auto-connects after Godot starts",
            not insp["isError"] and insp["structuredContent"]["return_value"]["root"] == "Main",
            insp,
        )

        # 3. xo_inspect rejects mutations with denied:.
        denied = mcp.request(
            "tools/call",
            {
                "name": "xo_inspect",
                "arguments": {"code": "return await tools.xo_node_create({ path: '/Nope', type: 'Node2D' });"},
            },
        )["result"]
        check(
            "mcp xo_inspect denies mutation",
            denied["isError"] and denied["content"][0]["text"].startswith("denied:"),
            denied,
        )

        # 4. xo_execute multi-step scene edit, Variant literals, groups, and batch rollback.
        exec_res = mcp.request(
            "tools/call",
            {
                "name": "xo_execute",
                "arguments": {
                    "code": """
                        await tools.xo_node_create({ path: "/McpActor", type: "Node2D" });
                        await tools.xo_node_property_set({
                            path: "/McpActor",
                            property_name: "position",
                            value: { variant_expression: "Vector2(12, 34)" },
                        });
                        const gSet = await tools.xo_node_group_set({ path: "/McpActor", groups: ["mcp_group"] });
                        const batch = await tools.xo_batch({
                            steps: [
                                { tool: "xo_node_create", arguments: { path: "/WillRollback", type: "Node2D" } },
                                { tool: "xo_node_property_set", arguments: { path: "/DoesNotExist", property_name: "name", value: "X" } },
                            ],
                        });
                        const props = await tools.xo_node_property_get({ path: "/McpActor", properties: ["position"] });
                        const tree = await tools.xo_scene_tree({});
                        const names = (tree.root_node.children || []).map(c => c.name);
                        const posEntry = (props.properties || []).find(p => p.name === "position");
                        return {
                            groups: gSet.groups,
                            batch_ok: batch.ok,
                            rolled_back: !names.includes("WillRollback"),
                            has_actor: names.includes("McpActor"),
                            pos: posEntry ? posEntry.value : null,
                        };
                    """
                },
            },
        )["result"]
        rv = exec_res.get("structuredContent", {}).get("return_value", {})
        check(
            "mcp xo_execute multi-step + groups + batch rollback",
            not exec_res["isError"]
            and rv.get("groups") == ["mcp_group"]
            and rv.get("batch_ok") is False
            and rv.get("rolled_back") is True
            and rv.get("has_actor") is True
            and "12" in str(rv.get("pos", "")),
            exec_res,
        )

        # 5. Windowed screenshot returns ImageContent for both image(shot.shots[0].image_data) and image(shot).
        if not HEADLESS:
            shot_res = mcp.request(
                "tools/call",
                {
                    "name": "xo_inspect",
                    "arguments": {
                        "code": """
                            const s = await tools.xo_editor_screenshot({ source: "viewport2d", max_resolution: 320 });
                            text("shots:", s);
                            image(s.shots[0].image_data);
                            image(s);
                        """
                    },
                },
            )["result"]
            img_blocks = [c for c in shot_res.get("content", []) if c.get("type") == "image"]
            txt_blocks = [c for c in shot_res.get("content", []) if c.get("type") == "text"]
            png_ok = (
                len(img_blocks) == 2
                and base64.b64decode(img_blocks[0]["data"]).startswith(b"\x89PNG\r\n\x1a\n")
                and img_blocks[0]["data"] == img_blocks[1]["data"]
            )
            redacted_ok = bool(txt_blocks) and "[image #1:" in txt_blocks[0]["text"] and img_blocks[0]["data"][:24] not in txt_blocks[0]["text"]
            check("mcp windowed screenshot ImageContent + redaction", not shot_res["isError"] and png_ok and redacted_ok, shot_res)

        # 6. Restart Godot while the SAME xo mcp server stays running -> first mutating call
        # must detect the restarted instance immediately and succeed on the first attempt!
        stop_editor(runtime, name, pid, env)
        pid = None
        info2 = launch_editor(runtime, project, name, env)
        pid = info2["processIdentifier"]

        reconn_mut = mcp.request(
            "tools/call",
            {
                "name": "xo_execute",
                "arguments": {"code": "return await tools.xo_node_create({ path: '/AfterRestart', type: 'Node2D' });"},
            },
        )["result"]
        check("mcp first mutating call succeeds after editor restart", not reconn_mut["isError"], reconn_mut)

        reconn = mcp.request(
            "tools/call",
            {"name": "xo_inspect", "arguments": {"code": "return (await tools.xo_editor_state()).readiness;"}},
        )["result"]
        check("mcp transparent reconnect after editor restart", not reconn["isError"], reconn)

        # 7. --read-only and --no-eval flags on xo mcp.
        mcp_ro = McpClient(extra_args=["--read-only", "--no-eval"], env=env)
        try:
            mcp_ro.request("initialize", {"protocolVersion": "2025-06-18"})
            ro_tools = [t["name"] for t in mcp_ro.request("tools/list")["result"]["tools"]]
            check("mcp --read-only omits xo_execute", ro_tools == ["xo_search", "xo_inspect"], ro_tools)
        finally:
            mcp_ro.close()

        mcp_noeval = McpClient(extra_args=["--no-eval"], env=env)
        try:
            mcp_noeval.request("initialize", {"protocolVersion": "2025-06-18"})
            ne = mcp_noeval.request(
                "tools/call",
                {"name": "xo_execute", "arguments": {"code": "return await tools.xo_eval({ code: '1+1' });"}},
            )["result"]
            check(
                "mcp --no-eval blocks xo_eval",
                ne["isError"] and ne["content"][0]["text"].startswith("denied:"),
                ne,
            )
        finally:
            mcp_noeval.close()

        # 8. CLI `xo api` and `xo js` (inline, --file, stdin '-', --read-only).
        api_search = xo_json("api", "search", "scene", "tree", env=env)
        check("cli xo api search", api_search["total_matches"] >= 1, api_search)
        api_desc = xo_json("api", "describe", "xo_scene_tree", env=env)
        check("cli xo api describe", api_desc["tools"][0]["name"] == "xo_scene_tree", api_desc)
        api_ns = xo_json("api", "namespace", "xo.scene", env=env)
        check("cli xo api namespace", api_ns["namespace"] == "xo.scene", api_ns)
        api_nss = xo_json("api", "namespaces", env=env)
        check("cli xo api namespaces", len(api_nss["namespaces"]) >= 30, api_nss)

        js_inline = xo("js", "const s = await tools.xo_editor_state(); text(s.godot_version);", env=env)
        check("cli xo js inline", len(js_inline.stdout.strip()) > 0, js_inline.stdout)

        script_file = work / "step.js"
        script_file.write_text("const t = await tools.xo_scene_tree({}); text(t.root_node.name);\n", encoding="utf-8")
        js_file = xo("js", "--file", str(script_file), env=env)
        check("cli xo js --file", js_file.stdout.strip() == "Main", js_file.stdout)

        js_stdin = xo("js", "-", input="const t = await tools.xo_scene_tree({}); text('stdin:' + t.root_node.name);\n", env=env)
        check("cli xo js stdin -", js_stdin.stdout.strip() == "stdin:Main", js_stdin.stdout)

        js_ro = xo("js", "--read-only", "await tools.xo_node_create({ type: 'Node2D' });", check=False, env=env)
        check("cli xo js --read-only denies mutation", js_ro.returncode != 0 and "denied:" in js_ro.stderr, js_ro.stderr)

    finally:
        if mcp is not None:
            mcp.close()
        if pid is not None:
            stop_editor(runtime, name, pid, env)
        shutil.rmtree(work, ignore_errors=True)

    finish()


if __name__ == "__main__":
    main()
