#pragma once

#include <string>
#include <vector>

#include "../log_capture.hpp"
#include "xo_protocol.hpp"

namespace xo {

class XoEditorPlugin;

/// Registers every request handler. Each handlers/*.cpp file adds one group.
void register_handlers(XoEditorPlugin &plugin);

void register_core_handlers(XoEditorPlugin &plugin);
void register_eval_handlers(XoEditorPlugin &plugin);
void register_editor_handlers(XoEditorPlugin &plugin); // editor.cpp: selection, mode, screenshot, undo, output
void register_scene_handlers(XoEditorPlugin &plugin);  // scene.cpp
void register_node_handlers(XoEditorPlugin &plugin);   // node.cpp
void register_file_handlers(XoEditorPlugin &plugin);   // file.cpp: file, script and path
void register_batch_handlers(XoEditorPlugin &plugin);  // batch.cpp
void register_run_handlers(XoEditorPlugin &plugin);    // run.cpp: project run/stop, debug
void register_game_handlers(XoEditorPlugin &plugin);   // game.cpp: game
void register_test_handlers(XoEditorPlugin &plugin);   // test.cpp: test
void register_project_handlers(XoEditorPlugin &plugin); // project.cpp: project setting/autoload/shader-global/types/class
void register_inputmap_handlers(XoEditorPlugin &plugin);// inputmap.cpp: inputmap
void register_signal_handlers(XoEditorPlugin &plugin);  // signal.cpp: signal
void register_resource_handlers(XoEditorPlugin &plugin);// resource.cpp: resource, curve, environment, gradient/noise textures
void register_animation_handlers(XoEditorPlugin &plugin);// animation.cpp: animation
void register_spriteframes_handlers(XoEditorPlugin &plugin);// spriteframes.cpp: spriteframes and AnimatedSprite
void register_tileset_handlers(XoEditorPlugin &plugin); // tileset.cpp: tileset
void register_tilemap_handlers(XoEditorPlugin &plugin); // tilemap.cpp: tilemap
void register_gridmap_handlers(XoEditorPlugin &plugin); // gridmap.cpp: gridmap
void register_workflow_handlers(XoEditorPlugin &plugin);// workflows.cpp: ui, theme, material, particles, camera, audio, csg
void register_navigation_handlers(XoEditorPlugin &plugin); // navigation.cpp: navigation
void register_shader_handlers(XoEditorPlugin &plugin);     // shader.cpp: shader and visual-shader
void register_export_handlers(XoEditorPlugin &plugin);  // export.cpp: export

/// For editorState: "live", "launching" or "stopped" (game.cpp).
std::string game_automation_state(XoEditorPlugin &plugin);

/// For editorState: active editor screen ("3d", "2d", "code", "gameplay", or plugin name).
std::string current_editor_mode_name();

/// For editorState: visible AcceptDialog / ConfirmationDialog windows waiting for an answer.
std::vector<proto::EditorDialog> open_editor_dialogs();

/// The entries of the Output log (the capture on 4.5+, the panel on 4.4).
std::vector<LogEntry> output_log_entries();
/// A position in the Output log: a capture seq (4.5+) or a panel line (4.4).
std::uint64_t output_log_mark();
/// The Output log entries from `mark` on. On 4.4 they come from the panel, and
/// its ERROR and WARNING lines get the source "error" and "warning".
std::vector<LogEntry> output_log_since(std::uint64_t mark);
/// One Output log entry as a console entry, with `index` and `source` set.
proto::DebugConsoleEntry output_console_entry(const LogEntry &e);

} // namespace xo
