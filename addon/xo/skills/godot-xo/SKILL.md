---
name: godot-xo
description: Design, review, teach, and build Godot 4.x games, and control a stock Godot 4.4+ editor (macOS, Linux, or Windows) through the `xo` command and the xo addon. Use this skill when the user mentions Godot, `xo`, GDScript, or a `.tscn`, `.tres`, `.gd`, `.gdshader` or `project.godot` file, or asks about "my game", "my scene" or "my player" in a Godot project. Design tasks - plan or review scene trees, node choices, physics, input, cameras, UI, performance and production; teach newcomers; find anti-patterns in GDScript, C#, Swift or other bindings. Control tasks - inspect or change a project that is open in the Godot editor (nodes, properties, signals, scripts, files, scenes, project settings, InputMap), take editor and game screenshots, run, debug and test the project, send input to the running game, and build UI, themes, materials, particles, audio, tilemaps, GridMaps and animations. For the Xogot app, use the xogot-game-design skill instead.
metadata:
  xo-version: "{{xo_version}}"
---

# Godot Game Design with xo

Give newcomers a clear starting path. Give working teams defaults that agree with the structure that they already have. Act on the project through `xo` when a Godot editor with the xo addon runs.

This skill is for the stock Godot editor (version 4.4 or later). It is not for the Xogot app.

## Existing project conventions come first

The guidance in this skill is a set of defaults. It is not a standard that a project must meet.

- When the project has an established pattern, follow that pattern. Examples: an event bus, autoload services, a state-machine framework, a directory layout, naming rules, a component system, or a script language.
- Use the idioms in this skill only where the project has no established pattern, or when you write a new system that has no precedent in the project.
- Make new code look like the code around it. Match its structure, naming, signal style, and comment density, also when the project differs from these defaults.
- Do not recommend a migration away from an existing decision unless the user asks, or the decision causes a concrete defect. A concrete defect is a bug, a crash, a measured performance problem, or an engine-correctness problem (for example, movement outside the physics step).
- When a default from this skill could help, mention it one time as an option. Do not repeat it, and do not apply it without agreement.
- A difference from these defaults is not a finding. Report it only when it causes a concrete failure mode.

## Acting on the project with `xo`

<!--xo-cli-only-->
The `xo` command controls a running Godot editor from the shell. The editor must have the xo addon (a GDExtension in `res://addons/xo/`). <!--xo-direct-only--><!--xo-path-only-->The command might not be on the path, so run it as {{xo}}.<!--xo-quoted-only--> Keep the quotes. In PowerShell, put `&` before the quoted path.<!--/xo-quoted-only--><!--/xo-path-only--><!--xo-name-only-->Run it as `xo`.<!--/xo-name-only--> <!--/xo-direct-only-->Use `xo` when the user asks you to inspect, change, or run a Godot project that is open in the editor. Use it instead of direct file edits or other indirect methods. The editor can keep unsaved changes that are not on the disk, so read and write project files through `xo`. Each `xo` edit goes into the undo history of the editor.
<!--xo-bundled-only-->

### Running `xo`

Run the `xo` executable bundled in the project's `addons/xo/cli/` folder for your OS and CPU architecture (relative to the Godot project root):

- macOS (Apple Silicon or Intel): `addons/xo/cli/macos-universal/xo`
- Linux (x86_64): `addons/xo/cli/linux-x86_64/xo`
- Linux (arm64): `addons/xo/cli/linux-arm64/xo`
- Windows (x86_64): `addons/xo/cli/windows-x86_64/xo.exe`
- Windows (arm64): `addons/xo/cli/windows-arm64/xo.exe`

Invoke the binary directly from your shell (not through a wrapper script). On macOS or Linux, if it fails with permission denied, run `chmod +x <binary>` once. If that binary is not present in the project, fall back to <!--xo-path-only-->`xo` on `PATH` or {{xo}}<!--xo-quoted-only--> (keep the quotes; in PowerShell, put `&` before the quoted path)<!--/xo-quoted-only--><!--/xo-path-only--><!--xo-name-only-->`xo` on `PATH`<!--/xo-name-only-->.
<!--/xo-bundled-only-->

### Get connected

Do these steps one time for each project:

```sh
xo addon install --path /path/to/project     # copy the addon into res://addons/xo/
xo launch --path /path/to/project            # start the editor and wait until xo can reach it
xo doctor --path /path/to/project            # examine Godot, the addon, and the running editors
xo list                                      # running editors and their names, for --app
```

- `xo launch` uses a running editor when one already has the project open. Add `--new-instance` to start one more editor.
- `xo launch --install-addon` installs or updates the addon first. Without the addon, `xo launch` stops with exit code 16.
- `xo launch --headless` starts an editor without a window, for CI and automation. A headless editor cannot take screenshots or play audio previews.
- When `xo` cannot find Godot, it stops with exit code 15. Give the executable with `--godot <path>`, set `XO_GODOT`, or run `xo godot set <path>`.
- An editor that the user started without `xo launch` shows in `xo list` when the project has the addon. If the user installed the addon while the editor was open and `xo list` does not show the editor, ask the user to start the editor again.
- `xo addon status --path <project>` tells if the addon in the project is current. Run `xo addon install` again after you update `xo`.

### Global flags

Every command accepts:

- `--output json|table|markdown`: output format (default: `json`)
- `--pretty`: pretty-print JSON
- `--app <name>`: target a specific Godot editor
- `--timeout <ms>`: request timeout in milliseconds (default: 30000)
- `--connect <host:port>` and `--token <token>`: connect to an editor over TCP instead of a local editor. `XO_TOKEN` can give the token.
- `-v`, `--verbose`: print diagnostic output to stderr

Use JSON when you parse the output. Add `--pretty` when a person reads it.

Without `--app`, `xo` uses the editor that has the project of the current directory open. When no editor has that project, and only one editor runs, `xo` uses that editor. When more than one editor runs, get their names with `xo list`. Then give `--app <name>` to each command. Names have the form `godot-N` and can change when an editor starts again. Do not keep a name for a long time. Get it again from `xo list` by its project path.
<!--/xo-cli-only-->
<!--xo-mcp-only-->
The `xo` MCP server (`xo mcp`) controls a running Godot editor through **three Code-Mode tools** backed by an embedded QuickJS-ng sandbox:

1. **`xo_search`** (read-only): Discover tools across the catalog.
   - `action: "search"` takes short keywords (`"camera"`, `"tilemap paint"`, `"shader validate"`) and returns **summaries only**.
   - `action: "describe_tool"` takes `names` (1–10 tool names) and returns full schemas, defaults, and Variant fields.
   - `action: "describe_namespace"` (`namespace: "xo.scene"`) returns the tools and instructions for one domain.
   - `action: "list_namespaces"` lists all namespaces and tool counts.
2. **`xo_inspect`** (read-only JS, default 30 s / max 120 s): Inspect scenes, nodes, scripts, resources, game state, screenshots, and read-only `dry_run: true` batches. Mutating calls fail with `denied:`.
3. **`xo_execute`** (full JS, default 60 s / max 600 s; omitted under `--read-only`): Edit scenes, nodes, scripts, shaders, and resources; run atomic `xo_batch` edits; run or test the game; evaluate GDScript.

Use `xo mcp` whenever the project is open in Godot. Do not edit project files directly while the editor runs. The editor keeps unsaved changes in memory, and `xo` edits record undo history.

If no editor is running, start one from a shell (or ask the user to open the project).<!--xo-bundled-only--> Run the bundled binary in `addons/xo/cli/<platform>/xo[.exe]` (`macos-universal/xo`, `linux-x86_64/xo`, `linux-arm64/xo`, `windows-x86_64/xo.exe`, `windows-arm64/xo.exe`) with `launch --path <project folder>`. If it is absent, fall back to <!--xo-path-only-->`xo` on `PATH` or {{xo}}<!--/xo-path-only--><!--xo-name-only-->`xo` on `PATH`<!--/xo-name-only-->.<!--/xo-bundled-only--><!--xo-direct-only--> Run `{{xo}} launch --path <project folder>`.<!--/xo-direct-only--> The same binary provides `doctor`, `api`, and `js` in the terminal.

### Discovery & read-only orientation

Follow the 3-step loop: **`xo_search` (`search`) → `xo_search` (`describe_tool`, 1–10 names) → `xo_inspect` or `xo_execute`**. List running instances first. Then call `xo_editor_state({})` in a `try` block so the script works with or without `app`:

```javascript
// Run in xo_inspect
const listing = await tools.xo_list_instances({});
try {
    const state = await tools.xo_editor_state({});
    const tree = state.current_scene ? await tools.xo_scene_tree({depth: 3, limit: 100}) : null;
    text({instances: listing.instances, state, root: tree ? tree.root_node : null});
} catch (err) {
    text({error: String(err), instances: listing.instances});
}
```

### Code-Mode JavaScript conventions

- **Globals**: `tools.xo_*()`, `searchTools(query, opts?)`, `describeTool(nameOrNames)`, `describeNamespace(ns)`, `ALL_TOOLS`, `text(...)` (`console.log`), `image(result)`, and `tempPath(filename?)`.
- **Canonical keys & Variant values**: Pass exact `snake_case` keys from `describe_tool`. Use plain JS literals for primitives and strings (`100`, `true`, `"Hero"`). Use `null` to clear a property. Typed vector/color/basis fields accept numeric arrays (`[1, 2, 3]`, `[1, 0, 0, 1]`) or `"#rrggbb"` / `"#rrggbbaa"` for `Color`. General Godot expressions use `{variant_expression: "Vector3(0, 1, 5)"}`.
- **Check `batch.ok` before saving**: Only call `xo_scene_save({})` when `batch.ok` is `true`.

```javascript
// Run in xo_execute
const batch = await tools.xo_batch({
    strict: true,
    steps: [
        {
            label: "create enemy",
            tool: "xo_node_create",
            arguments: {path: "/Enemy", type: "Node3D"}
        },
        {
            label: "position enemy",
            tool: "xo_node_property_set",
            arguments: {
                path: "/Enemy",
                property_name: "position",
                value: {variant_expression: "Vector3(0, 1, 5)"}
            }
        }
    ]
});
if (!batch.ok) {
    text({
        ok: false,
        failed_index: batch.failed_index,
        rollback_scope: batch.rollback_scope,
        steps: batch.steps,
        left_state: batch.left_state
    });
} else {
    const saved = await tools.xo_scene_save({});
    text({ok: true, saved});
}
```

- **Visual verification**: In `xo_execute`, clear the selection with `xo_editor_selection_set({paths: []})`. This removes selection tint and gizmos from the viewport. Then take the screenshot and attach it with `image(shot)`. In `xo_inspect`, call `xo_editor_screenshot` directly without changing the selection. Never print raw base64 (`text()` hides image handles automatically).

```javascript
// Run in xo_execute
await tools.xo_editor_selection_set({paths: []});
const shot = await tools.xo_editor_screenshot({source: "auto"});
image(shot);
text({source: shot.source, count: shot.shots.length});
```

### Error recovery

| Prefix | Meaning | What to do |
| --- | --- | --- |
| `validation:` | Bad or unknown argument key or type | Call `xo_search` (`describe_tool`) and fix the payload. |
| `denied:` | Mutating tool in `xo_inspect`, `--read-only`, `--no-eval`, or `xo_editor_quit` disabled | Move mutations to `xo_execute`, or stay within the server policy. |
| `not_ready:` | Editor busy importing/scanning or session warming up | Wait briefly and re-check `tools.xo_editor_state({})`. |
| `no_instance:` | No matching editor running, or multiple editors without `app` | Call `tools.xo_list_instances({})` and pass `app: "godot-N"`, or start Godot from a shell. |
| `timeout:` / `cancelled:` | Script or RPC exceeded `timeout_ms` or was cancelled | For read-only calls, retry with a larger `timeout_ms`. For mutations, **inspect editor state first** before retrying so edits do not apply twice. |
| `outcome_unknown:` | Transport dropped mid-flight during a mutation | **Never blindly retry.** Inspect `tools.xo_editor_state({})` / `tools.xo_scene_tree({})` first to see what applied. |
| `unsupported_headless:` / `no_game_session:` | Windowed-only action in headless editor, or no running game | Use a windowed editor for screenshots/audio preview, or start the game with `tools.xo_project_run(...)`. |
| `remote_error:` | Godot handler rejected the operation | Read the message and inspect `tools.xo_editor_output({limit: 20})`. |

Read [references/xo-mcp-codemode.md](references/xo-mcp-codemode.md) for sandbox limits, multi-instance targeting, `xo_batch` rollback / `left_state`, GDScript `xo_eval` pitfalls, and full workflow recipes.
<!--/xo-mcp-only-->

### Godot versions

`xo` operates with Godot 4.4 and later. Some features need Godot 4.5 or later:

- `new_errors_since_last_request` and `current_scene_unsaved` in <!--xo-cli-only-->`xo editor state`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_editor_state({})`<!--/xo-mcp-only-->.
- The `output` of <!--xo-cli-only-->`xo eval`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_eval(...)`<!--/xo-mcp-only-->. On 4.4 the reply has `output_capture: "unavailable"`.
- The `output` and `errors` of <!--xo-cli-only-->`xo game eval`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_game_eval(...)`<!--/xo-mcp-only-->.
- <!--xo-cli-only-->`xo scene close` and `xo scene create --unsaved`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_scene_close(...)` and `tools.xo_scene_create({unsaved: true, ...})`<!--/xo-mcp-only-->.

### Critical conventions

- **Editor node paths start at the root of the edited scene, and that root is `/`.** Its children are `/Child`, not `/SceneRootName/Child`. The name of the root node does not resolve. Do not use the relative `..` form. The *running* game uses different paths: `game` commands use the `/root/...` paths of the live tree, as <!--xo-cli-only-->`xo game tree`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_game_tree({})`<!--/xo-mcp-only--> shows them.
- **Godot paths** use `res://…` for the project and `user://…` for the writable user directory. Use <!--xo-cli-only-->`xo path resolve`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_path_resolve(...)`<!--/xo-mcp-only--> only when you give a path to a different tool.
<!--xo-cli-only-->
- **Property values** for `node property set` and `project setting set` go through Godot's `str_to_var`. Put strings in two sets of quotes: `'"hello"'`. Do not put inner quotes around structured values: `'Vector3(0,1,5)'`, `'Color(1,0,0,1)'`. Numbers need no quotes: `100`. The value `'"Vector3(0,1,5)"'` parses as a String, and `xo` refuses to assign it to a Vector3 property. To clear a property, use `--nil` with `node property set`. The value is a Variant literal, not GDScript: write `0.5`, not `.5`, and write `Vector2(0, 0)`, not `Vector2.ZERO`. A Control theme override is an ordinary property: `xo node property set /Insets theme_override_constants/margin_left 12`.
- **Negative values:** A negative number is a correct value, for example `xo node property set /Player ammo_max -1` and `--position -1,2,3`. The form `--position=-1,2,3` also operates. For other positional values that start with `-`, put `--` before the value: `xo node property set /Label text -- '-abc'`. The same form operates in `xo batch` steps.
- **Read before you edit.** Run `file read` before you write a `file edit`, so that your `--old-text` agrees with the bytes on the disk. If the file can have unsaved changes in the editor, run `file save` first.
<!--/xo-cli-only-->
<!--xo-mcp-only-->
- **Property values** in `tools.xo_node_property_set` and `tools.xo_project_setting_set` use plain JS literals (`"hello"`, `100`, `true`), `null` to clear a property, numeric arrays / `"#rrggbb"` for typed fields, and `{ variant_expression: "Vector3(0, 1, 5)" }` for general Godot expressions. Do **not** wrap string values in extra shell quotes (`'"hello"'`).
- **Read before you edit.** Call `tools.xo_file_read({ path })` before `tools.xo_file_edit` or `tools.xo_script_patch` so `old_text` matches the bytes on disk. If the file can have unsaved changes in the editor, call `tools.xo_file_save({ path })` first.
<!--/xo-mcp-only-->

### Changes that the editor can lose without an error

- **A script edit can reset the exported values of open instances.** When you change a script that has `@export` properties, the editor reloads the script. The instances of that script in open scenes can then get the default values of the script. The next `scene save` writes these defaults into the scene, and replaces the values that the instanced scenes set. After you edit such a script, reload each open scene that uses the script before you save it: <!--xo-cli-only-->`xo scene reload --script res://path/to/script.gd` or `xo scene reload res://path/to/scene.tscn`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_scene_reload({ script: "res://path/to/script.gd" })` or `tools.xo_scene_reload({ path: "res://path/to/scene.tscn" })`<!--/xo-mcp-only-->. **Warning:** `--script` / `{ script }` silently skips unsaved open scenes into `skipped_unsaved` without an error and ignores `force`. Always inspect `skipped_unsaved`; saving a skipped scene can overwrite instanced `@export` values with defaults. Reload an unsaved scene by path with `force` only if you want to discard its unsaved edits. After the save, examine the diff of the scene file.
- **Check scene ownership before you edit an instance.** An instanced scene is, for example, a glTF model or a prefab `.tscn`. A child added directly below the instance root belongs to the edited scene and saves without Editable Children. Edits to imported children need Editable Children. `xo` refuses changes that Godot would drop on save. Raw `eval` code can bypass this check. When an instance is editable, the saved file also keeps the current pose of each skeleton bone. This adds many `bones/N/...` lines to the diff.

### What you must not do

- Do not use node paths from memory. Get them with <!--xo-cli-only-->`xo scene tree` or `xo node find`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_scene_tree({})`<!--/xo-mcp-only-->, then use the exact paths that the command returns.
- Do not assume that your working directory is the Godot project. Use `res://` paths for project files.
- Do not change project files directly, also when you know their path. Always use `xo`.
- Do not start a second editor for a project that is open. Use <!--xo-cli-only-->`xo list`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_list_instances()`<!--/xo-mcp-only--> first.

<!--xo-cli-only-->
### Discover the surface

`xo` is the authority. When you are not sure, ask it:

```sh
xo --help
xo <command> [<subcommand>] --help
```

### The session loop

1. Orient. `xo editor state` shows the Godot version, the project, the current scene, the play status, `game_automation`, and `new_errors_since_last_request`.
2. Discover. `xo scene tree` or `xo node find` return the exact node paths. `xo file read` shows a file as the editor sees it.
3. Act. Use the structured command for the task (see the routing table below). Use `xo batch` when several steps must succeed or fail together. Use `xo eval` only when no structured command can do the job.
4. Verify. Run `xo editor state` for new errors, and `xo editor output` for prints and warnings. Run `xo project run --wait` to play the result when the next step must control the live game. `xo project run` saves the in-memory edits first, unless you add `--no-save`.
   - After a script change, read the `diagnostics` in the reply of `xo script create` or `xo script patch`. `xo file edit` does not check the script, so run `xo script check` after you use it on a `.gd` file.
   - After a visible change, clear the selection with `xo editor selection set --paths-json '[]'`. Then the selection tint and gizmos are not in the image. Take an `xo editor screenshot`, open the image file, and look at it. Do not report a visual result that you did not see.
5. Save. Run `xo scene save` when the user wants to keep the change. Tell the user when work is not saved. A `project run` without `--no-save` has already saved the edits.
6. Finish. Stop each game that you started. Before you report that the work is done, run `git status` when the project uses Git. Look for files that you did not make, for example a copy of a scene at `res://`, and for scene files that you did not intend to change.

### Everyday commands

```sh
xo editor state                                    # what is open, errors since last request, game status
xo scene tree                                      # node paths of the active scene
xo node find --type Camera3D                       # search by --name/--iname/--regex/--regexi/--type/--group
xo node property get /Camera3D position,fov        # omit names for all properties
xo node property set /Player health 100
xo node create /Camera3D --type Camera3D
xo file read res://player/player.gd
xo script patch res://player/player.gd --old-text 'var speed = 5.0' --new-text 'var speed = 7.5'   # returns diagnostics
xo script create res://player/player.gd --string 'extends Node3D'
xo script attach /Player res://player/player.gd
xo scene save
xo project run --wait ; xo project stop
xo editor screenshot /tmp/shot.png                 # --source game for the running game
xo editor output --limit 50                        # Output panel: prints, warnings, errors
```

### Creation syntax

Use a path followed by `--type` for these command groups:

| Group | Example | Settings |
| --- | --- | --- |
| Node | `xo node create /Camera3D --type Camera3D` | Use `--scene-type res://actors/enemy.tscn` to create a scene instance. |
| Resource | `xo resource create res://shapes/ball.tres --type SphereShape3D --property radius=0.5` | Repeat `--property KEY=VALUE` to set more properties. |

### When a command fails

Read the error message before you try again. Do not run the same command again without a change.

| Exit code | Meaning | What to do |
| --- | --- | --- |
| 1 | `xo` reported an error. The message is on stderr. | Read the message. Then run `xo editor state` and `xo editor output --limit 20` to find the cause. |
| 64 | The command line is not correct. | Run `xo <command> <subcommand> --help` and correct the arguments. |
| 4 | `xo` cannot find the addon files next to its executable. | Tell the user. `XO_ADDON_DIR` can give the folder. |
| 12, 13 | `xo doctor` found a problem with the registry or with an editor. | Read the report of `xo doctor`. |
| 15 | No usable Godot 4.4+ executable. | Give `--godot <path>`, set `XO_GODOT`, or run `xo godot set <path>`. |
| 16 | The project does not have the xo addon. | Run `xo addon install --path <project>`, or add `--install-addon` to `xo launch`. |
| 20, 21 | An export failed validation, or the export failed. | Read the messages in the reply. |
| 30, 31, 32 | `xo batch` was rejected, a step failed, or the rollback is incomplete. | See [references/xo-batch-and-eval.md](references/xo-batch-and-eval.md). |
| 40 | `xo test run` has failures, errors, or a timeout. | Read the report on stdout. |

Some errors are about the editor connection:

- "no Godot instances are running": run `xo launch --path <project folder>`, or ask the user to open the project in Godot with the xo addon.
- "more than one Godot instance is running": run `xo list`, then pass `--app <name>` to each command.
- "instance '…' not found": the editor started again, and it has a new name. Run `xo list` again.
- For other connection problems, run `xo doctor`. It examines the Godot executable, the addon, the registry, and the running editors.

### Where to read more

Read only the reference that the task needs.

| Task | Command groups | Reference |
| --- | --- | --- |
| Editor state, selection, undo, screenshots, output log, scene files, editor modes, quit, or ping | `editor`, `scene`, `ping` | [references/xo-editor-and-scenes.md](references/xo-editor-and-scenes.md) |
| Install the addon, launch or target editors | `addon`, `launch`, `list`, `activate`, `doctor`, `godot`, `--app` | [references/xo-editor-and-scenes.md](references/xo-editor-and-scenes.md) |
| Find, create, move, delete nodes; properties, transforms, arrays, groups; signal connections; scripts; resources; collision shapes | `node`, `signal`, `script`, `resource` | [references/xo-nodes-and-scripts.md](references/xo-nodes-and-scripts.md) |
| Read, edit, search, transfer files; project settings, autoloads, shader globals; InputMap; class docs | `file`, `path`, `project setting`, `project autoload`, `project shader-global`, `inputmap`, `project class` | [references/xo-project-files.md](references/xo-project-files.md) |
| Run, stop, debug; drive the running game with input and GDScript; run `test_*.gd` suites | `project run`, `debug`, `game`, `test` | [references/xo-run-debug-test.md](references/xo-run-debug-test.md) |
| Build UI, themes, materials, particles, cameras, audio, CSG, curves, environments, textures, TileSets, TileMapLayer cells, SpriteFrames, GridMap cells, animations | `ui`, `theme`, `material`, `particles`, `camera`, `audio`, `csg`, `resource`, `tileset`, `tilemap`, `spriteframes`, `gridmap`, `animation` | [references/xo-content-builders.md](references/xo-content-builders.md) |
| Run several commands as one undoable operation; run GDScript in the editor; eval compile errors; recipes for editable instances, typed array exports, navigation bakes, and audio bus layouts | `batch`, `eval` | [references/xo-batch-and-eval.md](references/xo-batch-and-eval.md) |
| Export presets and export builds | `export` | Run `xo export --help`. |
<!--/xo-cli-only-->
<!--xo-mcp-only-->
### The MCP session loop

1. **Orient & inspect** (in `xo_inspect`): Call `tools.xo_editor_state({})`, `tools.xo_scene_tree({})`, `tools.xo_node_property_get(...)`, and `tools.xo_file_read(...)` in a single script, filter nodes directly in JavaScript, and return only the data you need.
2. **Discover schemas** (in `xo_search`): Use `action: "search"` then `action: "describe_tool"` (batching up to 10 names) before calling unfamiliar tools.
3. **Act** (in `xo_execute`): Prefer structured `tools.xo_*` calls and `tools.xo_batch` over `tools.xo_eval`.
4. **Verify**: Check `diagnostics` from `xo_script_create` / `xo_script_patch` (or run `xo_script_check` after `xo_file_edit`), inspect `xo_editor_state` / `xo_editor_output`, clear selection (`tools.xo_editor_selection_set({paths: []})`) and capture `image(await tools.xo_editor_screenshot({source: "auto"}))` for visible changes, or run `xo_project_run` (pass `noSave: true` if you do not want it to save unsaved scenes) / `xo_test_run`. Close any dialog you opened with `tools.xo_editor_dialog_close(...)`.
5. **Save & finish**: Call `tools.xo_scene_save({})` when keeping edits, stop any running game (`tools.xo_project_stop({})`), and check `git status` when the project uses Git.

Read [references/xo-mcp-codemode.md](references/xo-mcp-codemode.md) for deeper Code-Mode recipes and runtime limits.
<!--/xo-mcp-only-->

## Workflow

Use this workflow for design, review, teaching, and build tasks. When you act on a project that is open in the Godot editor, do each step that reads or changes the project through the session loop above.

1. Establish the game before you suggest architecture.
   - Identify the central player verbs and the smallest playable loop.
   - Determine whether the project is 2D, 3D, or hybrid.
   - Determine genre, target platforms, primary inputs, weakest device, expected content scale, and multiplayer needs when they have an effect on the answer.
   - Ask only for missing facts that would change the recommendation. Otherwise, state a reasonable assumption and continue.
2. Examine the project when one is available.
   - When an editor with the xo addon runs, inspect the project through `xo`: <!--xo-cli-only-->`xo editor state`, `xo scene tree`, `xo file read`, `xo project setting get`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_editor_state({})`, `tools.xo_scene_tree({})`, `tools.xo_file_read(...)`, `tools.xo_project_setting_get(...)`<!--/xo-mcp-only-->. Otherwise, read the files directly.
   - Read `project.godot`, representative `.tscn`/`.tres` files, scripts, autoloads, input actions, collision layers, renderer choice, and the project tree.
   - Record the conventions the project already uses: architecture patterns, communication style, data layout, naming, and language. These conventions have priority over the defaults in this skill.
   - Trace ownership and lifetime through the real scene boundaries. Do not infer architecture from filenames alone.
   - Keep the diagnosis in the requested scope. Do not implement a fix when the user asks only for a review.
3. Use the shared guidance in [references/core-principles.md](references/core-principles.md) to fill gaps. Do not use it to replace choices the project already made.
4. Load only the domain references that you need:
   - Read [references/2d-principles.md](references/2d-principles.md) for 2D games, pixel art, tilemaps, 2D cameras, or 2D physics.
   - Read [references/3d-principles.md](references/3d-principles.md) for 3D scale, imports, transforms, lighting, navigation, materials, or rendering.
   - Read [references/production-and-review.md](references/production-and-review.md) for UI, audio, accessibility, profiling, production plans, project reviews, testing, or release readiness.
   - Read all four design references when you produce a curriculum or a broad onboarding guide.
<!--xo-cli-only-->
   - Read the `xo-*` reference named in the routing table above when you act on a project that is open in the editor.
<!--/xo-cli-only-->
<!--xo-mcp-only-->
   - Read [references/xo-mcp-codemode.md](references/xo-mcp-codemode.md) for Code-Mode sandbox limits, `xo_batch` rollback / `left_state`, `xo_eval` pitfalls, and workflow recipes.
<!--/xo-mcp-only-->
5. For new work, choose the smallest architecture that supports the demonstrated game.
   - Avoid speculative systems and generic frameworks before the first playable loop.
   - Distinguish a durable principle from a project-specific choice.
   - Explain the exceptions when you recommend a strong default.
6. Verify version-sensitive claims against the official Godot documentation when exact current behavior is important. Prefer the Godot primary documentation, and state the Godot version you assume. With the editor running, <!--xo-cli-only-->`xo project class <Class> --docs`<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_project_class({name: "<Class>", include_docs: true})`<!--/xo-mcp-only--> gives the class documentation of the engine build in use.

## Response patterns

### Plan a game or feature

Start with the playable slice. Then give these items, as necessary:

1. player loop and feedback;
2. proposed scene tree with ownership;
3. public methods, signals, and exported configuration;
4. Resources or other data definitions;
5. input, physics, camera, UI, and audio choices;
6. target-device constraints;
7. milestones and validation criteria.

For a feature in an existing project, put the feature into the project's current structure. Use its existing autoloads, buses, base classes, and data formats.

For a new project, do not start with a universal inventory, service locator, event bus, or state-machine framework unless the demonstrated requirements need one. If the project already has one of these systems, use it.

### Review a project or proposal

Start with the most important findings, in order of severity. For each finding:

- cite the related file, scene, node path, or supplied design detail;
- explain the concrete failure mode or maintenance cost;
- recommend the smallest corrective change that agrees with the project's conventions;
- identify the concern as correctness, maintainability, game feel, accessibility, or performance;
- do not claim a performance problem without measurement or strong structural evidence.

If a different approach would give a clear benefit, put it in a short, optional section after the findings.

End with what is already sound and the next three changes that are worth making.

### Teach a newcomer

Teach one complete vertical slice before you show a catalog of nodes. Connect each engine concept to a visible result in the game. Introduce an abstraction only after the learner meets the problem that it solves.

### Write code

Use the project's existing language, style, and patterns. When the project has no example for the code you write, use the idioms in this skill. If no language is specified, use typed Godot 4.x GDScript and say that the architecture is language-independent. Keep examples small so that they show the idiom and do not bring in a framework.

When the editor runs and the user wants the change applied, apply it through `xo`: <!--xo-cli-only-->`xo script create` or `xo script patch` for scripts, `xo file edit` for other text files, `xo node create` and `xo node property set` for scene structure<!--/xo-cli-only--><!--xo-mcp-only-->`tools.xo_script_create` or `tools.xo_script_patch` for scripts, `tools.xo_file_edit` for other text files, `tools.xo_node_create` and `tools.xo_node_property_set` for scene structure<!--/xo-mcp-only-->. Then verify it with step 4 of the session loop.

## Default checks

Use these checks as defaults for new projects and new code. Some items are engine facts and not style choices (for example, physics work in the physics step, and a correct body type for the owner of motion). Report a violation of an engine fact only when it causes a real defect.

- Organize scenes by ownership and lifetime, not only by spatial appearance.
- Treat scenes as reusable game objects, nodes as capabilities, and Resources as data.
- Prefer direct commands to owned children, and signals for facts that parents or peers observe.
- Use semantic Input Map actions, not physical keys, in gameplay logic.
- Put physics movement and queries in the fixed physics step.
- Match `Area`, `StaticBody`, `RigidBody`, or `CharacterBody` to the owner of the motion.
- Keep collision shapes simpler and more stable than the visible geometry.
- Treat camera, feedback, UI scaling, audio, and accessibility as gameplay systems.
- Choose the renderer and content budgets from the target hardware backward.
- Profile representative exported builds before you recommend optimizations.

## Tone

Be decisive enough to give newcomers a path. Do not present one scene-tree shape as a law of Godot. Prefer "start with this because…" to "always do this."
