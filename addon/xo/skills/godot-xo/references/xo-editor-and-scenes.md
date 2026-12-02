# xo: Editor State, Screenshots, Scenes, and Editors

## Contents

- Inspect the editor
- Reload scenes after a script change
- Screenshots
- Output log and errors
- Editor modes
- Work with scenes
- Reload and quit
- Install the addon, launch and target editors

## Inspect the editor

Show what is open: the Godot version, the project, the current scene, and the play and capture status. The reply also gives `new_errors_since_last_request` (Godot 4.5+) and `game_automation` (`stopped`, `launching`, or `live`). With one call, you know if your last command caused an error and if a game runs:

```sh
xo editor state
```

Show the current editor mode (one of `3d`, `2d`, `gameplay`, `code`, or a plugin name). `code` is the Script screen, and `gameplay` is the Game screen:

```sh
xo editor mode get
```

Show what is selected:

```sh
xo editor selection get
```

Replace the editor selection. Give one node path for each argument, or use `--paths-json`:

```sh
xo editor selection set /Player /Enemy
```

Undo or redo editor actions. These commands use Scene > Undo and Scene > Redo, so the undo history of the editor stays correct:

```sh
xo editor undo
xo editor undo --count 3
xo editor redo
```

Show the path of the active scene:

```sh
xo scene current
```

Show the node tree of the active scene. For a large scene, use `--depth`, `--offset`, and `--limit`:

```sh
xo scene tree
xo scene tree --depth 2 --limit 200
```

## Reload scenes after a script change

```sh
xo scene reload res://levels/one.tscn            # reload one scene from disk
xo scene reload res://levels/one.tscn --force    # also discard its unsaved changes
```

After you change a script that has `@export` properties, reload each open scene that uses the script before you save it. See "Changes that the editor can lose without an error" in SKILL.md.

## Screenshots

Use `editor screenshot` to see what the editor or the game shows before and after a change. Follow the screenshot rules in step 4 of the session loop in SKILL.md: clear the selection first, and look at the image before you describe it.

```sh
xo editor screenshot /tmp/shot.png                                       # the 3D viewport
xo editor screenshot --source viewport2d /tmp/2d.png                     # the 2D viewport
xo editor screenshot --source game /tmp/game.png                         # the running game
xo editor screenshot --view-target "/Player,/Enemy" --coverage /tmp/shots.png
xo editor screenshot --max-resolution 0 /tmp/full.png
xo editor screenshot --source game --allow-stale /tmp/game.png           # last frame (stale) when the game does not answer
```

Flags:

- `--source`: `viewport` (3D, the default), `viewport2d` (2D), `cinematic`, or `game`.
- `--max-resolution N`: the maximum length of the longest edge (default 640). `0` keeps the native resolution.
- `--view-target "/Player,/Enemy"`: a comma-separated list of `Node3D` paths to put in the frame. Use it only with `--source viewport`.
- `--coverage`: with `--view-target`, writes more than one image to show all the targets. The output path becomes a base name, and each file gets a suffix.
- `--session <id>`, `--timeout S`: with `--source game`, the debug session to capture from, and the time in seconds to wait for its reply. Give `--session` when more than one game is attached. Session ids have the form `debug-N`.
- `--allow-stale`: with `--source game`, gives the last frame of the session when the game does not answer.
- `--elevation`, `--azimuth`, `--fov`: in degrees. Give `null` to keep the current camera value.

Know these limits of screenshots:

- **Headless editor.** An editor that `xo launch --headless` started cannot take screenshots. The command fails with error 1002. A headless game draws nothing, so `--source game` also fails there.
- **Editor mode.** Run `xo editor mode get` before a `viewport` or `viewport2d` capture. If the capture gives an empty frame, run `xo editor mode set 3d` (or `2d` for `viewport2d`) and capture again.
- **Temporary camera.** `--view-target`, `--coverage`, and `cinematic` render in a temporary viewport with its own camera. That viewport has no editor preview sky or sun, so the lighting can be different from the editor.
- **Size.** `--source game` with `--max-resolution 0` gives the pixel size of the game window, not the design size of the project. On a high-DPI display, a 1920 × 1080 project can give a larger image. Scale the images before you compare them.
- **Gizmos.** `--source viewport` shows the gizmos of lights, cameras, and other nodes. For a clean image, add a temporary `Camera3D` in the running game with `xo game eval`, then use `--source game`. You can also use `--source cinematic`.
- **Short effects.** A muzzle flash or a hit effect can show for less than 0.1 seconds, so a usual screenshot does not show it. Pause the tree in the game immediately after the effect (`tree.paused = true` through `xo game eval`). Take the `--source game` screenshot, then set `tree.paused = false`.
- **Look at the image.** Tests find wrong rules, but they do not find a wrong appearance: an arena that is too small, or an animation that moves one hand while the other hand holds the weapon. Look at the screenshots of each new animation and effect before you report the result.

`--source cinematic` needs a `Camera3D` with `current = true`. To aim it, use `xo eval '…get_node("Cam").look_at_from_position(Vector3(…), Vector3(…))'`.

## Output log and errors

`xo editor output` reads the Output panel of the editor: `print()` output, warnings, and errors. It does not need a debug session. `xo debug console` reads the same log. The output of a running game is also in this log, with `source: "game"`.

```sh
xo editor output --limit 50
xo editor output --since <cursor>                     # only entries newer than the `cursor` of a previous reply
xo editor output --follow                             # print new entries until Ctrl-C
xo editor clear                                       # clear the Output panel
xo editor clear --errors                              # remove only errors and warnings from the xo view
```

On Godot 4.4, `xo` reads the Output panel text. Its `ERROR:` and `WARNING:` lines become `error` and `warning` entries.

## Editor modes

Switch the editor between built-in modes (`3d`, `2d`, `gameplay`, `code`) or a plugin screen:

```sh
xo editor mode set 3d
xo editor mode set "<plugin screen name>"
```

## Work with scenes

```sh
xo scene list                                       # open scenes
xo scene list --all                                 # every scene in the project
xo scene activate res://main.tscn                   # open; creates a tab if necessary
xo scene save                                       # save current
xo scene save-as --path res://main_v2.tscn          # save current with a new path
xo scene create --path res://levels/level_2.tscn --root-type Node2D --root-name Level
xo scene new --unsaved --root-type Node2D           # untitled scene, nothing on disk (Godot 4.5+)
```

`scene list` returns the full `res://` path for each scene. Use that path with `scene activate` and other scene commands.

`scene create` (alias `scene new`) writes the file immediately. `--root-type` accepts `2d`, `3d`, `ui`, `none`, a node class, or a script `class_name`. With `--unsaved`, you get an untitled scene in the editor: a new tab with unsaved changes. The file does not exist until you run `scene save`. With `--unsaved`, `--path` is optional, and the later save uses it.

After `save-as`, Godot 4.5 and later keep the old path on the tab. Thus `scene activate <old path>` fails with a message.

Find if work is not saved, and what the next undo does:

```sh
xo scene state                                      # current scene: unsaved, undo/redo depth
xo scene state --all                                # every open tab, plus the undo history
```

`xo scene delete` and `xo scene rename` also manage scene files. See their `--help` for the flags.

`xo scene extract` saves a node as its own scene and replaces the node with an instance of that scene. `--copy-only` keeps the node as it is. The transform of the node moves into the root of the new scene, so set the position of each instance after the extract. To add more copies, use `node duplicate` or `node create --scene-type`:

```sh
xo scene extract /Level/Cart --path res://parts/cart.tscn
xo node create /Level/Cart2 --scene-type res://parts/cart.tscn
```

`xo scene close` closes a scene tab (Godot 4.5+). It does not delete the file. Without a path, it closes the current scene. If the scene has unsaved changes, the command stops, unless you give `--save` or `--discard`. A different tab then becomes active, so run `scene activate` for the scene that you want next.

```sh
xo scene close                                      # the current scene
xo scene close res://parts/cart.tscn --save
```

You cannot delete, rename, or create again a scene that is open. Close it first. To make a scene again from nothing, close it, run `scene delete`, then run `scene create`.

## Reload and quit

```sh
xo scene reload --force                               # discard the in-memory scene and reload it from disk
xo editor quit --save                                 # save, then quit (--discard drops unsaved work)
```

Without `--save` or `--discard`, `editor quit` refuses to quit when a scene has unsaved changes.

## Install the addon, launch and target editors

```sh
xo addon install --path /path/to/project       # copy the addon into res://addons/xo/
xo addon status --path /path/to/project        # is the addon in the project current?
xo addon remove --path /path/to/project        # remove the addon
xo launch --path /path/to/project              # start the editor, or use the one that has the project open
xo launch --path /path/to/project --install-addon --headless
xo launch --path /path/to/project --new-instance --name godot-test
xo godot show                                  # the Godot executable that xo launches
xo godot set /path/to/Godot                    # store the Godot executable
xo list                                        # running editors and their names, for --app
xo ping "<instance-name>"                      # check liveness
xo activate "<instance-name>"                  # bring an editor to the front
xo doctor --path /path/to/project              # diagnose Godot, the addon, the registry, and the editors
```

`xo launch` waits until the editor answers (120 seconds by default; change it with `--wait-timeout`). Put extra Godot arguments after `--`.

`xo activate` fails with error 1002 in a headless editor.

Automatic target selection ignores the game processes. Thus, after `xo project run`, `xo` still selects the editor. Use `--app` when more than one editor runs.
