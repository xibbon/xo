// Each cmd_*.cpp file adds one verb group to the CLI11 tree. The groups
// mirror the CommandsXo/xoCmd*.swift files.
#pragma once

#include <CLI11.hpp>

namespace xo::cli {

void add_instance_commands(CLI::App &app); // list, ping, activate, call
void add_launch_commands(CLI::App &app);   // launch, godot, addon
void add_doctor_command(CLI::App &app);
void add_editor_commands(CLI::App &app);
void add_eval_command(CLI::App &app);
void add_scene_commands(CLI::App &app);
void add_node_commands(CLI::App &app);
void add_file_commands(CLI::App &app);
void add_script_commands(CLI::App &app);
void add_path_commands(CLI::App &app);
void add_batch_command(CLI::App &app);
void add_project_commands(CLI::App &app); // project run/stop/destination/setting/autoload/shader-global/types/class
void add_debug_commands(CLI::App &app);
void add_game_commands(CLI::App &app);
void add_test_commands(CLI::App &app);
void add_inputmap_commands(CLI::App &app);    // inputmap
void add_signal_commands(CLI::App &app);      // signal
void add_resource_commands(CLI::App &app);    // resource
void add_animation_commands(CLI::App &app);   // animation
void add_spriteframes_commands(CLI::App &app);// spriteframes
void add_tileset_commands(CLI::App &app);     // tileset
void add_tilemap_commands(CLI::App &app);     // tilemap
void add_gridmap_commands(CLI::App &app);     // gridmap
void add_workflow_commands(CLI::App &app);    // ui, theme, material, particles, camera, audio, csg
void add_navigation_commands(CLI::App &app);  // navigation
void add_shader_commands(CLI::App &app);      // shader
void add_visual_shader_subcommand(CLI::App *material); // material visual-shader
void add_export_commands(CLI::App &app);      // export
void add_skill_commands(CLI::App &app);       // skill list/install/remove
void add_mcp_command(CLI::App &app);          // mcp
void add_js_commands(CLI::App &app);          // js, api

/// Adds a top-level command that acts on the CLI or the host (files, processes,
/// the configuration) and not on the editor. `batch` refuses these commands
/// before it starts them, because a batch step runs until its first editor
/// request. Use this, not add_subcommand, for each such command.
CLI::App *add_local_command(CLI::App &app, const std::string &name, const std::string &description);
bool is_local_command(const std::string &name);

/// Adds the global options and every verb to a root app. `batch` builds a new
/// tree for each step, so no state from one step goes to the next.
void build_cli(CLI::App &app);

/// The command that runs when no verb is given (`xo` alone lists instances).
void run_default_command();

} // namespace xo::cli
