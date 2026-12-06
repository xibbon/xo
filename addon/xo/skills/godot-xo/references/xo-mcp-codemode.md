# `xo mcp`: Code-Mode Sandbox & Workflow Reference

Use this reference alongside `SKILL.md` when driving stock Godot (4.4+) through the `xo mcp` server (`xo_search`, `xo_inspect`, `xo_execute`).

## Sandbox globals and limits

Each `xo_inspect` and `xo_execute` call runs in a fresh, isolated embedded **QuickJS-ng** runtime inside `xo` with no filesystem (`std`/`os`), network, or process APIs (64 MiB memory cap, 1 MiB stack cap). On timeout or MCP `notifications/cancelled`, QuickJS bytecode execution and any in-flight RPC wait are interrupted immediately.

| Global | Behavior |
|---|---|
| `tools.<name>(args?)` | Async bridge to every catalog tool plus `tools.xo_list_instances({})` (and `tools.xo_editor_quit(...)` only when `--allow-quit` is enabled). Omitting `args` defaults to `{}`. |
| `ALL_TOOLS` | Frozen sorted summary array: `{name, namespace, effect, description}`. |
| `searchTools(query, opts?)` | Ranked keyword search (`opts`: `{namespace?, effect?, limit?}`). Returns summaries only. |
| `describeTool(nameOrNames)` | Full schema for one tool name or an array of 1–10 names, with `suggestions` hints for typos. |
| `describeNamespace(name)` | Namespace description, instructions, and tool list. |
| `text(...values)` | Appends text / compact JSON to output. Automatically redacts image handles as `[image #N: image/png — call image(...) to view]`. |
| `console.log/info/warn/error` | Alias to `text(...)` with the same image redaction. |
| `image(value)` | Attaches an MCP `ImageContent` block from a handle, an image field (`shot.shots[0].image_data`, `atlas.image_base64`), or a whole tool result (`image(shot)`). |
| `tempPath(filename?)` | Returns a normalized path inside the system temporary directory (for tools that expect a scratch file path). |

**Output and timeout caps**:
- **Text output**: capped at **256 KiB** per call with an explicit truncation marker. If a script returns a non-`undefined` value and never calls `text()`, the return value is emitted as text automatically.
- **Images**: capped at **8 images** per call.
- **Timeouts**: `xo_inspect` defaults to **30 s** (max **120 s**); `xo_execute` defaults to **60 s** (max **600 s**). Pass `timeout_ms` on the MCP tool call when a bake, export, or test run needs longer.

**Server policy & connection flags** (configured where `xo mcp` is launched):
- `--app <name>`: pin a default Godot editor instance.
- `--connect <host:port> --token <token>`: connect to a remote TCP editor listener.
- `--read-only`: omit `xo_execute` from `tools/list` and reject execution calls.
- `--no-eval`: block `xo_eval`, `xo_game_eval`, and `xo_debug_eval`.
- `--allow-quit`: opt in to exposing `xo_editor_quit`.
- `--timeout <ms>`: override default `xo_execute` timeout (`1000`–`600000`).

## Multi-instance targeting

`xo mcp` starts offline and can answer `xo_search` and `tools.xo_list_instances({})` even before Godot is open. Each entry in `instances` has `{name, project_path, transport, pid, default}` (only editor instances are listed). Pass `app: "<name>"` on `xo_inspect` / `xo_execute` to pin every call in that script to one editor. Without `app`, each tool call resolves the target again (by `--connect`, `--app`, cwd `project.godot`, single running editor, or foreground window on Windows), so always resolve by `project_path` and pass `app` whenever more than one editor can be open. Instance names like `godot-1` change across restarts; do not cache them across sessions.

```javascript
// Run in xo_inspect
const listing = await tools.xo_list_instances({});
const summary = listing.instances.map(item => ({
    name: item.name,
    project_path: item.project_path,
    is_default: item.default
}));
text({default_instance: listing.default_instance, editors: summary});
```

Read-only calls (`effect == "read"`) automatically reconnect and retry once if Godot restarts while `xo mcp` stays open. Mutating calls never silently retry across a broken transport (`outcome_unknown:`) so edits cannot be double-applied.

## `xo_batch` deep-dive

Use `xo_batch` when several edits must succeed or fail together as one undoable operation. Each step is `{tool, arguments, label?}` (not a CLI argv array).

- **Undoable vs. permanent steps**: Node, AnimationPlayer (except preview), TileMap, GridMap, and UI edits are undoable. Resource builders that set a node property are also undoable. File writes, script writes, project settings, theme files, and scene open/save/close/reload cannot be undone. These report `capability: "none"` in `dry_run` and `rollback_scope: "partial"` on failure. Pass `strict: true` to reject those steps before the batch starts.
- **Validation order**: Attach a script before a later step sets its `@export` property. Later steps can reference nodes created by earlier `xo_node_create` or `xo_ui_build` steps, including Control theme overrides (`theme_override_constants/margin_left`). Deleting and recreating a path creates a fresh subtree.
- **Disallowed batch tools**: Project run/stop, debug run/control, screenshots, export runs, eval, `xo_game_*`, `xo_test_*`, and `xo_editor_quit` cannot run inside a batch. For node groups in a batch, use `xo_node_group_set`.
- **Retry safely with `rollback_scope` and `left_state`**: Only save the scene when `ok` is `true`. When `ok` is `false`, inspect `failed_index`, `rollback_scope`, `steps`, and `left_state` (`current_scene`, `unsaved_scenes`, `scenes_opened`, `resume_index`, `next_step`):
  - `rollback_scope == "full"`: all earlier steps were undone (`resume_index` is `0`); fix the failing step and re-run the batch.
  - `rollback_scope == "partial"` or `"failed"`: `resume_index` is `null` and earlier steps marked `status: "not_rolled_back"` kept their effects. **Do not re-run the full batch.** Follow `left_state.next_step`, inspect the scene and files, close any unwanted opened tabs, and run a new batch containing only the remaining changes. Do not claim a rollback beyond what the reply reports.
- **Sequential ordering**: For non-batch dependent edits, `await` calls sequentially rather than using `Promise.all` (concurrent promises do not form an atomic unit).

```javascript
// Run in xo_execute
const tree = await tools.xo_scene_tree({depth: 2});
const playerGroups = ["actors", "player"];
const steps = [
    {
        label: "assign player groups",
        tool: "xo_node_group_set",
        arguments: {path: "/Player", groups: playerGroups}
    }
];
text({root: tree.root_node.path, dryRun: await tools.xo_batch({steps, dry_run: true, strict: true})});
```

## GDScript evaluation (`xo_eval`, `xo_game_eval`, `xo_debug_eval`)

Use `xo_eval` only when no structured tool exists (inspect the catalog with `xo_search` first). Structured tools validate arguments, keep undo history, and enforce scene ownership.

- `xo_eval` runs as an `@tool extends EditorScript` with `mode: "expression"` or `mode: "script"`. Its native timeout defaults to **10 s** (max **60 s** via `timeout_ms`). `xo_eval` can bypass scene-ownership checks and is blocked if the server runs with `--no-eval`.
- **Common compile errors**: GDScript cannot infer static types with `:=` from an untyped `Variant`. Use explicit type annotations (`var p: String = "res://" + f`, `var s: PhysicsDirectSpaceState3D = ...`) and typed math helpers (`maxf`, `minf`, `clampf` instead of `max`, `min`, `clamp` with `:=`).
- **Tasks that commonly require `xo_eval`**:
  - Marking an instanced scene editable (`root.set_editable_instance(root.get_node("Model"), true)`).
  - Setting typed array exports such as `Array[PackedScene]`.
  - Configuring `NavigationMesh` bake properties (`geometry_source_geometry_mode`, `geometry_collision_mask`, `filter_baking_aabb`) before `xo_navigation_bake`.
  - Creating audio bus layouts (`AudioServer.add_bus`, `ResourceSaver.save(AudioServer.generate_bus_layout(), "res://default_bus_layout.tres")`).
  - Measuring merged global AABBs across an instanced scene's `VisualInstance3D` nodes.

```javascript
// Run in xo_execute
text(await tools.xo_eval({code: "Engine.get_version_info()", mode: "expression"}));
```

## Common workflow recipes

### Patch a script, check diagnostics, and reload `@export` scenes

`xo_scene_reload({script})` reloads saved open scenes that reference the script and **skips unsaved scenes into `skipped_unsaved` without an error** (it ignores `force`). Check `skipped_unsaved` before saving any scene so instanced `@export` overrides are not overwritten with defaults.

```javascript
// Run in xo_execute
const patched = await tools.xo_script_patch({
    path: "res://player/player.gd",
    old_text: "var speed = 5.0",
    new_text: "var speed = 7.5"
});
const check = await tools.xo_script_check({path: "res://player/player.gd"});
const reloaded = await tools.xo_scene_reload({script: "res://player/player.gd"});
text({
    patched,
    diagnostics: check.diagnostics,
    reloaded: reloaded.reloaded,
    skipped_unsaved: reloaded.skipped_unsaved
});
```

### Run the project, check live state/errors, run test suites, and clean up

`xo_project_run` saves unsaved editor edits by default; pass `noSave: true` when you do not want to overwrite unsaved scenes on disk. `xo_game_status` returns immediately (`"stopped"` briefly before launch becomes visible, then `"launching"` while the game starts), so poll it with a deadline until the game leaves `"launching"`, then read errors and stop in `finally`.

```javascript
// Run in xo_execute
let gameStatus = null;
let errors = null;
const runResult = await tools.xo_project_run({destination: "editor", scene: "res://main.tscn", noSave: true});
try {
    const start = Date.now();
    let sawLaunch = false;
    let waiting = true;
    while (waiting) {
        gameStatus = await tools.xo_game_status({});
        const elapsed = Date.now() - start;
        if (gameStatus.state === "launching") sawLaunch = true;
        waiting = (gameStatus.state === "launching" && elapsed < 10000) ||
                  (gameStatus.state === "stopped" && !sawLaunch && elapsed < 5000);
    }
    errors = await tools.xo_debug_errors({});
} finally {
    await tools.xo_project_stop({});
}
const tests = await tools.xo_test_run({root: "res://tests"});
text({runResult, gameStatus, errors, summary: tests.summary});
```

### Clear selection, capture screenshots, and inspect TileSet atlas images

```javascript
// Run in xo_execute
await tools.xo_editor_selection_set({paths: []});
const shot = await tools.xo_editor_screenshot({source: "auto"});
image(shot);
const atlas = await tools.xo_tileset_source_export_image({
    target: {node_path: "/TileMapLayer"},
    source_id: 0
});
image(atlas.image_base64);
text({shot_source: shot.source, atlas: {width: atlas.width, height: atlas.height}});
```

### Close self-opened dialogs

```javascript
// Run in xo_execute
await tools.xo_editor_dialog_close({id: "dialog-id"});
```

## Terminal fallback and bootstrap commands

When no Godot editor is running, or when diagnosing connection issues outside MCP, run <!--xo-bundled-only-->the bundled binary in `addons/xo/cli/<platform>/xo` (`.exe` on Windows; falls back to <!--xo-path-only-->`xo` on `PATH` or `{{xo}}`<!--/xo-path-only--><!--xo-name-only-->`xo` on `PATH`<!--/xo-name-only-->)<!--/xo-bundled-only--><!--xo-direct-only-->`{{xo}}`<!--/xo-direct-only--> in a shell:

<!--xo-bundled-only-->
```sh
addons/xo/cli/<platform>/xo addon install --path <project folder>   # install or update res://addons/xo/
addons/xo/cli/<platform>/xo launch --path <project folder>          # launch Godot and wait until xo connects
addons/xo/cli/<platform>/xo list                                    # inspect running Godot instances
addons/xo/cli/<platform>/xo doctor --path <project folder>          # diagnose Godot, addon, and socket issues
addons/xo/cli/<platform>/xo api search camera                       # CLI access to the same catalog search
addons/xo/cli/<platform>/xo api describe xo_node_property_set       # CLI access to full tool schemas
addons/xo/cli/<platform>/xo js --read-only --file inspect.js        # run a JS file from bash, PowerShell, or cmd.exe
```
<!--/xo-bundled-only-->
<!--xo-direct-only-->
```sh
{{xo}} addon install --path <project folder>   # install or update res://addons/xo/
{{xo}} launch --path <project folder>          # launch Godot and wait until xo connects
{{xo}} list                                    # inspect running Godot instances
{{xo}} doctor --path <project folder>          # diagnose Godot, addon, and socket issues
{{xo}} api search camera                       # CLI access to the same catalog search
{{xo}} api describe xo_node_property_set       # CLI access to full tool schemas
{{xo}} js --read-only --file inspect.js        # run a JS file from bash, PowerShell, or cmd.exe
```
<!--/xo-direct-only-->
