#!/usr/bin/env python3
"""batch: recording, validation, execution, and rollback through the editor undo history."""

import json

from harness import Editor, check, finish, xo, xo_json


def batch(steps, *flags, check_rc=None):
    p = xo("batch", "--json", json.dumps(steps), *flags, check=False)
    out = json.loads(p.stdout) if p.stdout.strip().startswith("{") else None
    return p, out


def node_exists(path):
    r = xo_json("eval", f'EditorInterface.get_edited_scene_root().get_node_or_null("{path.lstrip("/")}") != null')
    return r.get("result") == "true"


with Editor() as ed:
    # A dry run validates a node that an earlier step creates, and runs nothing.
    steps = {"steps": [{"args": ["node", "create", "/Hero", "--type", "Sprite2D"], "label": "hero"},
                       ["node", "property", "set", "/Hero", "position", "Vector2(10, 20)"]]}
    p, out = batch(steps, "--dry-run")
    check("dry run passes", p.returncode == 0 and out["ok"] and out["dry_run"], p.stdout + p.stderr)
    check("dry run validates each step", [s["status"] for s in out["steps"]] == ["validated", "validated"], out)
    check("dry run keeps the label and the command",
          out["steps"][0].get("label") == "hero" and out["steps"][0].get("command") == "node create /Hero --type Sprite2D",
          out["steps"][0])
    check("dry run creates nothing", not node_exists("/Hero"))

    # A real run.
    p, out = batch(steps)
    check("batch runs", p.returncode == 0 and out["ok"] and out["executed_count"] == 2, p.stdout + p.stderr)
    check("batch step replies have a kind", out["steps"][0]["reply"]["kind"] == "nodeCreated", out["steps"][0])
    check("batch counts undo actions", all(s["undo_actions_committed"] >= 1 for s in out["steps"]), out)
    r = xo_json("eval", 'EditorInterface.get_edited_scene_root().get_node("Hero").position')
    check("batch set the property", r.get("result") == "(10.0, 20.0)", r)

    # A step fails at run time: the earlier steps are undone.
    steps = [["node", "create", "/Temp", "--type", "Node2D"],
             ["node", "rename", "/Temp", "Temp2"],
             ["node", "property", "set", "/Temp2", "position", "Vector2("]]
    p, out = batch(steps)
    check("failed step exits 31", p.returncode == 31, f"rc={p.returncode} {p.stdout} {p.stderr}")
    check("failed step is reported", out and out["failed_index"] == 2 and out["steps"][2]["status"] == "failed", out)
    check("rollback is full", out and out["rolled_back"] and out["rollback_scope"] == "full", out)
    check("rolled back steps", out and [s["status"] for s in out["steps"][:2]] == ["rolled_back", "rolled_back"], out)
    check("rollback removed the nodes", not node_exists("/Temp") and not node_exists("/Temp2"))
    check("rollback kept the earlier batch", node_exists("/Hero"))
    before, after = out["undo_before"], out["undo_after"]
    check("undo position is back at the start", before["scene_action_index"] == after["scene_action_index"],
          json.dumps([before, after]))

    # --no-rollback keeps the steps before the failure.
    p, out = batch(steps, "--no-rollback")
    check("no-rollback exits 31", p.returncode == 31, p.stderr)
    check("no-rollback keeps the nodes", node_exists("/Temp2"))
    xo("node", "delete", "/Temp2")

    # A step that undoes its own batch work: the rollback must not undo the
    # user's work from before the batch.
    xo("node", "create", "/Mine", "--type", "Node2D")
    fail_step = ["node", "property", "set", "/Mine", "position", "Vector2("]
    p, out = batch([["node", "create", "/U", "--type", "Node"], ["editor", "undo"], fail_step])
    check("undo in batch: step fails", out and out["failed_index"] == 2 and out["rollback_scope"] == "partial"
          and out["undo_after"] == out["undo_before"], p.stdout + p.stderr)
    check("undo in batch: user node kept", node_exists("/Mine") and not node_exists("/U"), out)

    # A step that undoes work from before the batch: the rollback is skipped.
    p, out = batch([["editor", "undo"], fail_step])
    check("undo below start: rollback skipped", out and out["rollback_scope"] == "failed"
          and "before the batch" in (out.get("rollback_error") or ""), out)
    xo("editor", "redo")
    check("undo below start: redo gives the node back", node_exists("/Mine"))
    xo("node", "delete", "/Mine")

    # Validation catches a node that does not exist, and nothing runs.
    p, out = batch([["node", "create", "/A", "--type", "Node2D"], ["node", "delete", "/Nope"]])
    check("validation failure exits 30", p.returncode == 30, p.stderr)
    check("validation names the node", out and "not found: /Nope" in (out["steps"][1].get("error") or ""), out)
    check("validation runs nothing", not node_exists("/A"))

    # Commands that cannot be recorded.
    p, out = batch([["list"]])
    check("host command rejected", p.returncode == 30 and out and "cannot be batched" in out["steps"][0]["error"],
          p.stdout + p.stderr)

    # Each local command is refused before it starts. `skill remove` must not
    # delete the skill folder and then be rejected.
    xo_json("skill", "install", "--agent", "claude", "--path", str(ed.project))
    skill = ed.project / ".claude" / "skills" / "godot-xo" / "SKILL.md"
    for step in (["skill", "remove", "--agent", "claude", "--path", str(ed.project)],
                 ["skill", "install", "--agent", "codex", "--path", str(ed.project)],
                 ["doctor"], ["launch"], ["godot", "clear"], ["addon", "remove"], ["list"], ["activate"]):
        p, out = batch([step], "--dry-run")
        check(f"local command `{step[0]}` rejected",
              p.returncode == 30 and out and "cannot be batched" in out["steps"][0]["error"], p.stdout + p.stderr)
    check("the rejected skill steps changed nothing",
          skill.is_file() and not (ed.project / ".agents").exists())
    p, out = batch([["editor", "state"]])
    check("unbatchable request rejected", p.returncode == 30 and "cannot run inside a batch" in p.stdout,
          p.stdout + p.stderr)
    p, out = batch([["node", "create"]])
    check("parse error rejected", p.returncode == 30 and out and out["steps"][0]["status"] == "invalid",
          p.stdout + p.stderr)

    # --strict refuses a step that cannot be rolled back.
    p, out = batch([["scene", "save"]], "--strict", "--dry-run")
    check("strict refuses scene save", p.returncode == 30 and "--strict" in p.stdout, p.stdout + p.stderr)

    # Input shapes.
    p = xo("batch", "--json", "[]", check=False)
    check("empty batch is a usage error", p.returncode == 64 and "no steps" in p.stderr, p.stderr)
    p = xo("batch", check=False, input=json.dumps([["node", "create", "/FromStdin", "--type", "Node"]]))
    check("steps from stdin", p.returncode == 0 and node_exists("/FromStdin"), p.stdout + p.stderr)

    # uiBuild node without explicit name defaults to its type name in batch preflight.
    unnamed_ui = [
        ["ui", "build", "--parent", "/", "--spec", '{"type": "VBoxContainer", "children": [{"type": "Label"}]}'],
        ["node", "property", "set", "/VBoxContainer/Label", "text", '"hello"'],
    ]
    p_ui, r_ui = batch(unnamed_ui, "--dry-run")
    check("batch dry-run resolves unnamed uiBuild node by type name",
          p_ui.returncode == 0 and r_ui and r_ui["ok"] is True and all(s["status"] == "validated" for s in r_ui["steps"]),
          p_ui.stdout + p_ui.stderr)
    # Duplicate unnamed siblings mark their parent opaque so downstream paths are unchecked rather than rejected.
    dup_ui = [
        ["ui", "build", "--parent", "/", "--spec", '{"type": "HBoxContainer", "children": [{"type": "Button"}, {"type": "Button"}]}'],
        ["node", "property", "set", "/HBoxContainer/Button2", "text", '"second"'],
    ]
    p_dup, r_dup = batch(dup_ui, "--dry-run")
    check("batch dry-run marks duplicate unnamed uiBuild parent opaque",
          p_dup.returncode == 0 and r_dup and r_dup["ok"] is True
          and r_dup["steps"][1]["status"] == "validated",
          p_dup.stdout + p_dup.stderr)

    table = xo("--output", "table", "batch", "--dry-run", "--json",
               json.dumps([["node", "delete", "/FromStdin"]])).stdout.splitlines()
    check("table output", table[0].split("\t")[:3] == ["index", "command", "status"], table)

finish()
