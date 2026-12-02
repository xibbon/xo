// Instance-level requests: ping, info, activate, editorState, editorQuit.
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/project_settings.hpp>

#include "../godot_util.hpp"
#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

/// Scene paths with unsaved changes. Returns false when the editor cannot tell.
bool unsaved_scenes(PackedStringArray &out) {
    const auto paths = unsaved_scene_paths();
    if (!paths)
        return false;
    out = *paths;
    return true;
}

proto::EditorState editor_state(const XoEditorPlugin &plugin) {
    EditorInterface *ei = EditorInterface::get_singleton();
    Node *root = ei->get_edited_scene_root();
    const bool playing = ei->is_playing_scene();
    const bool importing = filesystem_busy();

    proto::EditorState state;
    state.godot_version = plugin.descriptor().godot_version;
    state.extension_version = plugin.descriptor().extension_version;
    state.project_name = to_std(String(ProjectSettings::get_singleton()->get_setting("application/config/name", "")));
    state.is_playing = playing;
    if (root != nullptr) {
        state.current_scene = to_std(root->get_scene_file_path());
        PackedStringArray unsaved;
        if (unsaved_scenes(unsaved))
            state.current_scene_unsaved = state.current_scene.empty() || unsaved.has(root->get_scene_file_path());
    }

    state.mode = current_editor_mode_name();
    if (auto dialogs = open_editor_dialogs(); !dialogs.empty())
        state.dialogs = std::move(dialogs);
    state.game_automation = game_automation_state(const_cast<XoEditorPlugin &>(plugin));
    // A headless editor starts a headless game, which draws nothing.
    state.game_capture_ready = !plugin.descriptor().headless && *state.game_automation == "live";
    if (LogCapture::get().available())
        state.new_errors_since_last_request = LogCapture::get().errors_since_baseline();

    state.readiness = "ready";
    if (importing)
        state.readiness = "importing";
    else if (playing)
        state.readiness = "playing";
    else if (root == nullptr)
        state.readiness = "no_scene";
    return state;
}

} // namespace

void register_core_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    XoEditorPlugin *p = &plugin;

    d.add("ping", [p](const RequestContext &) { return instance_info_json(p->descriptor()); });
    d.add("info", [p](const RequestContext &) {
        // The same as the hello reply: instance info, methods and topics.
        json info = instance_info_json(p->descriptor());
        info["capabilities"] = p->dispatcher().methods();
        info["topics"] = p->dispatcher().topics();
        return info;
    });

    d.add("activate", [p](const RequestContext &) {
        if (p->descriptor().headless)
            throw RpcError(err::UnsupportedHeadless, "activate is not available in a headless editor");
        DisplayServer *ds = DisplayServer::get_singleton();
        ds->window_move_to_foreground();
        ds->window_request_attention();
        return instance_info_json(p->descriptor());
    });

    d.on<proto::method::editorState>([p](const proto::Empty &) { return editor_state(*p); });

    d.on<proto::method::editorQuit>([p](const proto::EditorQuitRequest &req) {
        if (req.save && req.discard)
            throw RpcError(err::InvalidParams, "--save and --discard are mutually exclusive");
        proto::EditorQuitResult result;
        if (req.save) {
            EditorInterface::get_singleton()->save_all_scenes();
            result.saved = true;
        } else if (!req.discard) {
            PackedStringArray unsaved;
            if (!unsaved_scenes(unsaved))
                throw RpcError(err::Generic,
                               "this Godot version cannot report unsaved scenes; pass --save or --discard");
            if (!unsaved.is_empty()) {
                json paths = json::array();
                for (int64_t i = 0; i < unsaved.size(); ++i)
                    paths.push_back(to_std(unsaved[i]));
                throw RpcError(err::Generic, "unsaved changes; pass --save or --discard", {{"unsaved_scenes", paths}});
            }
        }
        p->request_quit();
        result.quitting = true;
        return result;
    });
}

void register_handlers(XoEditorPlugin &plugin) {
    register_core_handlers(plugin);
    register_eval_handlers(plugin);
    register_editor_handlers(plugin);
    register_scene_handlers(plugin);
    register_node_handlers(plugin);
    register_file_handlers(plugin);
    register_batch_handlers(plugin);
    register_run_handlers(plugin);
    register_game_handlers(plugin);
    register_test_handlers(plugin);
    register_project_handlers(plugin);
    register_inputmap_handlers(plugin);
    register_signal_handlers(plugin);
    register_resource_handlers(plugin);
    register_animation_handlers(plugin);
    register_spriteframes_handlers(plugin);
    register_tileset_handlers(plugin);
    register_tilemap_handlers(plugin);
    register_gridmap_handlers(plugin);
    register_workflow_handlers(plugin);
    register_navigation_handlers(plugin);
    register_shader_handlers(plugin);
    register_export_handlers(plugin);
}

} // namespace xo
