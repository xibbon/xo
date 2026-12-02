// Runs in the game process and answers the `game *` requests that the editor
// forwards over the remote debugger. Port of
// Xogot/Editor/Automation/GameAutomationAgent.swift.
//
// Everything here runs on the main thread of the game: the capture callback
// comes from the remote debugger poll, and scheduled work runs from
// SceneTree.process_frame.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <godot_cpp/classes/input_event_with_modifiers.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>

#include "xo_protocol.hpp"

namespace xo {

class XoGameAgent : public godot::Object {
    GDCLASS(XoGameAgent, godot::Object)

public:
    /// Called at the SCENE initialization level. In a game that runs with the
    /// remote debugger, it installs the agent when the main loop starts.
    static void initialize();
    static void uninitialize();

    bool capture(const godot::String &message, const godot::Array &data);
    void on_frame();
    void on_eval_completed(const godot::Variant &value, std::int64_t id);

protected:
    static void _bind_methods();

private:
    static void install();

    struct PendingEval {
        godot::Variant instance; // keeps the script instance alive
        godot::Variant state;    // the GDScriptFunctionState of the coroutine
        std::uint64_t start_msec = 0;
        std::uint64_t deadline_msec = 0;
        std::string mode;
    };

    struct InputBatch {
        std::int64_t id = 0;
        std::int64_t start_frame = 0;
        std::int64_t end_frame = 0;
        std::int64_t delivered = 0;
        std::vector<std::string> warnings;
    };

    godot::SceneTree *tree() const;
    std::int64_t frame() const;
    bool is_tree_suspended() const;
    bool stalled() const;
    void ensure_frame_hook();
    void schedule(std::int64_t at_frame, std::function<void()> run);

    void reply(std::int64_t id, const json &payload);
    void reply_error(std::int64_t id, const std::string &error);

    godot::Node *resolve_node(const std::optional<std::string> &path) const;
    proto::GameNodeEntry entry(godot::Node *node, std::int64_t depth) const;

    json op_ping() const;
    json op_tree(const proto::GameTreeRequest &req) const;
    json op_node(const proto::GameNodeRequest &req) const;
    json op_ui_list(const proto::GameUIListRequest &req) const;
    json op_actions(const proto::GameActionsRequest &req) const;
    json op_perf(const proto::GamePerfRequest &req) const;
    json op_screenshot() const;
    void op_input(std::int64_t id, const proto::GameInputRequest &req);
    void op_eval(std::int64_t id, const proto::GameEvalRequest &req);

    int deliver(const proto::GameInputEvent &step, bool pressed, std::vector<std::string> &warnings);
    void deliver_motion(godot::Vector2 position, godot::Vector2 relative, const std::vector<std::string> &modifiers);
    godot::Vector2 position_for(const proto::GameInputEvent &event) const;
    void reply_eval(std::int64_t id, const godot::Variant &value, bool awaited, std::uint64_t start_msec,
                    const std::string &mode);

    bool frame_hook_ = false;
    std::uint64_t last_tick_msec_ = 0;
    std::int64_t process_ticks_ = 0;
    mutable std::uint64_t suspend_probe_id_ = 0;
    std::vector<std::pair<std::int64_t, std::function<void()>>> scheduled_;
    std::map<std::int64_t, PendingEval> pending_evals_;
    std::optional<godot::Vector2> last_mouse_;
};

} // namespace xo
