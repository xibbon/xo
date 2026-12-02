#include "xo_game_agent.hpp"

#include <algorithm>

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/engine_debugger.hpp>
#include <godot_cpp/classes/gd_script.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/marshalls.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_action.hpp>
#include <godot_cpp/classes/input_event_joypad_button.hpp>
#include <godot_cpp/classes/input_event_joypad_motion.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/input_map.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "game_automation.hpp"
#include "game_input.hpp"
#include "godot_util.hpp"

using namespace godot;

namespace xo {

namespace {

XoGameAgent *s_agent = nullptr;

constexpr const char *kPausedAtBreak =
    "the game is paused at a breakpoint; run `xo debug errors`, then `xo debug resume`";

struct AgentError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string dump(const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

} // namespace

void XoGameAgent::_bind_methods() {}

void XoGameAgent::initialize() {
    if (Engine::get_singleton()->is_editor_hint())
        return;
    // The main loop and the debugger are not ready at this level yet.
    callable_mp_static(&XoGameAgent::install).call_deferred();
}

void XoGameAgent::install() {
    EngineDebugger *debugger = EngineDebugger::get_singleton();
    if (s_agent != nullptr || debugger == nullptr || !debugger->is_active())
        return;
    if (debugger->has_capture(game::kCapture))
        debugger->unregister_message_capture(game::kCapture);
    s_agent = memnew(XoGameAgent);
    // A headless window is 64x64 pixels, so input at game coordinates misses
    // the controls. Give the root the window size of the project.
    SceneTree *t = s_agent->tree();
    if (t != nullptr && DisplayServer::get_singleton()->get_name() == String("headless")) {
        ProjectSettings *ps = ProjectSettings::get_singleton();
        const Vector2i size(ps->get_setting("display/window/size/viewport_width", 1152),
                            ps->get_setting("display/window/size/viewport_height", 648));
        if (size.x > 0 && size.y > 0)
            t->get_root()->set_size(size);
    }
    debugger->register_message_capture(game::kCapture, callable_mp(s_agent, &XoGameAgent::capture));
    Array hello;
    hello.push_back(game::kProtocolVersion);
    hello.push_back(OS::get_singleton()->get_process_id());
    hello.push_back(to_godot(json(game::ops()).dump()));
    debugger->send_message(game::kHelloMessage, hello);
}

void XoGameAgent::uninitialize() {
    if (s_agent == nullptr)
        return;
    EngineDebugger *debugger = EngineDebugger::get_singleton();
    if (debugger != nullptr && debugger->has_capture(game::kCapture))
        debugger->unregister_message_capture(game::kCapture);
    memdelete(s_agent);
    s_agent = nullptr;
}

// ---------------------------------------------------------------------------
// Dispatch

bool XoGameAgent::capture(const String &message, const Array &data) {
    if (data.size() < 2)
        return true;
    const std::int64_t id = data[0];
    const std::string op = to_std(message);
    const auto &known = game::ops();
    if (std::find(known.begin(), known.end(), op) == known.end()) {
        reply_error(id, "unknown automation op '" + op + "'");
        return true;
    }
    try {
        const json params = json::parse(to_std(String(data[1])));
        if (op == "ping")
            reply(id, op_ping());
        else if (op == "tree")
            reply(id, op_tree(proto::decode<proto::GameTreeRequest>(params)));
        else if (op == "node")
            reply(id, op_node(proto::decode<proto::GameNodeRequest>(params)));
        else if (op == "ui_list")
            reply(id, op_ui_list(proto::decode<proto::GameUIListRequest>(params)));
        else if (op == "actions")
            reply(id, op_actions(proto::decode<proto::GameActionsRequest>(params)));
        else if (op == "perf")
            reply(id, op_perf(proto::decode<proto::GamePerfRequest>(params)));
        else if (op == "screenshot")
            reply(id, op_screenshot());
        else if (op == "input")
            op_input(id, proto::decode<proto::GameInputRequest>(params));
        else if (op == "eval")
            op_eval(id, proto::decode<proto::GameEvalRequest>(params));
        else if (op == "frame") {
            ensure_frame_hook();
            game::FrameStatus fs;
            fs.suspended = is_tree_suspended();
            fs.process_ticks = process_ticks_;
            fs.frame = frame();
            reply(id, fs);
        }
    } catch (const std::exception &e) {
        reply_error(id, e.what());
    }
    return true;
}

void XoGameAgent::reply(std::int64_t id, const json &payload) {
    Array data;
    data.push_back(id);
    data.push_back(true);
    data.push_back(to_godot(dump(payload)));
    data.push_back(String());
    EngineDebugger::get_singleton()->send_message(game::kReplyMessage, data);
}

void XoGameAgent::reply_error(std::int64_t id, const std::string &error) {
    Array data;
    data.push_back(id);
    data.push_back(false);
    data.push_back(String());
    data.push_back(to_godot(error));
    EngineDebugger::get_singleton()->send_message(game::kReplyMessage, data);
}

// ---------------------------------------------------------------------------
// Frame clock

SceneTree *XoGameAgent::tree() const { return Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop()); }

std::int64_t XoGameAgent::frame() const { return static_cast<std::int64_t>(Engine::get_singleton()->get_process_frames()); }

bool XoGameAgent::is_tree_suspended() const {
    SceneTree *t = tree();
    if (t == nullptr)
        return false;
    if (::xo::has_method(t, "is_suspended"))
        return static_cast<bool>(t->call("is_suspended"));
    Window *root = t->get_root();
    if (root == nullptr)
        return false;
    // A PROCESS_MODE_ALWAYS internal node stays processable while the tree is
    // paused, and only returns can_process() == false when the tree is suspended.
    Node *probe = suspend_probe_id_ != 0 ? Object::cast_to<Node>(ObjectDB::get_instance(suspend_probe_id_)) : nullptr;
    if (probe == nullptr || !probe->is_inside_tree()) {
        probe = memnew(Node);
        probe->set_name("__xo_suspend_probe");
        probe->set_process_mode(Node::PROCESS_MODE_ALWAYS);
        root->add_child(probe, false, Node::INTERNAL_MODE_BACK);
        suspend_probe_id_ = static_cast<std::uint64_t>(probe->get_instance_id());
    }
    return !probe->can_process();
}

bool XoGameAgent::stalled() const {
    return last_tick_msec_ != 0 && Time::get_singleton()->get_ticks_msec() - last_tick_msec_ > game::kStalledFrameMsec;
}

void XoGameAgent::ensure_frame_hook() {
    // Only the ops that need a frame clock connect it, so a game that nobody
    // automates has no per-frame callback.
    SceneTree *t = tree();
    if (frame_hook_ || t == nullptr)
        return;
    t->connect("process_frame", callable_mp(this, &XoGameAgent::on_frame));
    frame_hook_ = true;
}

void XoGameAgent::schedule(std::int64_t at_frame, std::function<void()> run) {
    scheduled_.emplace_back(at_frame, std::move(run));
}

void XoGameAgent::on_frame() {
    const std::int64_t current = frame();
    last_tick_msec_ = Time::get_singleton()->get_ticks_msec();
    // process_frame fires while the tree is suspended too; only count frames that processed nodes.
    if (!is_tree_suspended())
        ++process_ticks_;
    if (!scheduled_.empty()) {
        std::vector<std::function<void()>> due;
        std::vector<std::pair<std::int64_t, std::function<void()>>> later;
        for (auto &item : scheduled_) {
            if (item.first <= current)
                due.push_back(std::move(item.second));
            else
                later.push_back(std::move(item));
        }
        scheduled_.swap(later);
        if (!due.empty()) {
            for (auto &run : due)
                run();
            Input::get_singleton()->flush_buffered_events();
        }
    }
    for (auto it = pending_evals_.begin(); it != pending_evals_.end();) {
        if (last_tick_msec_ < it->second.deadline_msec) {
            ++it;
            continue;
        }
        const std::int64_t id = it->first;
        const std::uint64_t waited = it->second.deadline_msec - it->second.start_msec;
        Object *state = it->second.state;
        const Callable done = callable_mp(this, &XoGameAgent::on_eval_completed).bind(id);
        if (state != nullptr && state->is_connected("completed", done))
            state->disconnect("completed", done);
        it = pending_evals_.erase(it);
        reply_error(id, "evaluation timed out after " + std::to_string(waited) + " ms while awaiting");
    }
}

// ---------------------------------------------------------------------------
// Scene inspection

json XoGameAgent::op_ping() const {
    game::Ping ping;
    ping.pid = OS::get_singleton()->get_process_id();
    ping.frame = frame();
    SceneTree *t = tree();
    ping.paused = t != nullptr && t->is_paused();
    MainLoop *loop = Engine::get_singleton()->get_main_loop();
    ping.main_loop = loop != nullptr ? to_std(loop->get_class()) : "none";
    return ping;
}

Node *XoGameAgent::resolve_node(const std::optional<std::string> &raw) const {
    SceneTree *t = tree();
    if (t == nullptr)
        throw AgentError("the game has no scene tree yet");
    Window *root = t->get_root();
    std::string path = raw.value_or("");
    const auto b = path.find_first_not_of(' ');
    path = b == std::string::npos ? "" : path.substr(b, path.find_last_not_of(' ') - b + 1);
    if (path.empty() || path == "/" || path == "/root")
        return root;
    if (Node *node = root->get_node_or_null(NodePath(to_godot(path))))
        return node;
    if (path.rfind("/root/", 0) == 0) {
        if (Node *node = root->get_node_or_null(NodePath(to_godot(path.substr(6)))))
            return node;
    }
    throw AgentError("node not found in the running game: " + path);
}

proto::GameNodeEntry XoGameAgent::entry(Node *node, std::int64_t depth) const {
    proto::GameNodeEntry e;
    e.class_name = to_std(node->get_class());
    Ref<Script> script = node->get_script();
    if (script.is_valid()) {
        const String path = script->get_path();
        if (!path.is_empty())
            e.script = to_std(path);
        if (::xo::has_method(script.ptr(), "get_global_name")) {
            const String global = String(script->call("get_global_name"));
            if (!global.is_empty())
                e.class_name = to_std(global);
        }
    }
    if (Object::cast_to<CanvasItem>(node) != nullptr || Object::cast_to<Node3D>(node) != nullptr)
        e.visible = static_cast<bool>(node->get("visible"));
    e.path = to_std(String(node->get_path()));
    e.name = to_std(String(node->get_name()));
    e.depth = depth;
    e.child_count = node->get_child_count();
    e.instance_id = static_cast<std::int64_t>(node->get_instance_id());
    const String scene_file = node->get_scene_file_path();
    if (!scene_file.is_empty())
        e.scene_file = to_std(scene_file);
    return e;
}

json XoGameAgent::op_tree(const proto::GameTreeRequest &req) const {
    Node *root = resolve_node(req.root);
    const std::int64_t max_depth = req.depth < 0 ? game::kDefaultTreeDepth : req.depth;
    proto::GameTreeResult result;
    std::function<void(Node *, std::int64_t)> walk = [&](Node *node, std::int64_t depth) {
        if (result.nodes.size() >= game::kMaxTreeNodes) {
            result.truncated = true;
            return;
        }
        result.nodes.push_back(entry(node, depth));
        if (max_depth > 0 && depth >= max_depth) {
            if (node->get_child_count() > 0)
                result.truncated = true;
            return;
        }
        for (int32_t i = 0; i < node->get_child_count(); ++i)
            walk(node->get_child(i), depth + 1);
    };
    walk(root, 0);
    result.root = to_std(String(root->get_path()));
    return result;
}

json XoGameAgent::op_node(const proto::GameNodeRequest &req) const {
    Node *node = resolve_node(req.path);
    proto::GameNodeResult result;
    result.node = entry(node, 0);
    const TypedArray<StringName> groups = node->get_groups();
    for (int64_t i = 0; i < groups.size(); ++i)
        result.groups.push_back(to_std(String(StringName(groups[i]))));
    if (req.props) {
        std::vector<std::string> seen;
        const TypedArray<Dictionary> list = node->get_property_list();
        for (int64_t i = 0; i < list.size(); ++i) {
            const Dictionary info = list[i];
            const std::string name = to_std(String(info.get("name", "")));
            const int64_t usage = info.get("usage", 0);
            if (name.empty() || name[0] == '_' || !(usage & PROPERTY_USAGE_EDITOR) ||
                (usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP)))
                continue;
            if (std::find(seen.begin(), seen.end(), name) != seen.end())
                continue;
            seen.push_back(name);
            const int64_t type = info.get("type", 0);
            const String class_name = info.get("class_name", "");
            proto::GamePropertyEntry p;
            p.name = name;
            p.type = type == Variant::OBJECT && !class_name.is_empty()
                         ? to_std(class_name)
                         : to_std(Variant::get_type_name(static_cast<Variant::Type>(type)));
            p.value = game::variant_string(node->get(to_godot(name)));
            result.properties.push_back(std::move(p));
        }
    }
    return result;
}

namespace {

bool control_disabled(Control *control) {
    const Variant disabled = control->get("disabled");
    if (disabled.get_type() == Variant::BOOL && static_cast<bool>(disabled))
        return true;
    const Variant editable = control->get("editable");
    return editable.get_type() == Variant::BOOL && !static_cast<bool>(editable);
}

std::optional<std::string> control_text(Control *control) {
    if (auto *option = Object::cast_to<OptionButton>(control)) {
        const int32_t selected = option->get_selected();
        if (selected >= 0)
            return to_std(option->get_item_text(selected));
        return std::nullopt;
    }
    const Variant text = control->get("text");
    if (text.get_type() == Variant::STRING)
        return to_std(String(text));
    const Variant placeholder = control->get("placeholder_text");
    if (placeholder.get_type() == Variant::STRING && !String(placeholder).is_empty())
        return to_std(String(placeholder));
    return std::nullopt;
}

} // namespace

json XoGameAgent::op_ui_list(const proto::GameUIListRequest &req) const {
    Node *root = resolve_node(req.root);
    proto::GameUIListResult result;
    std::function<void(Node *)> walk = [&](Node *node) {
        if (auto *control = Object::cast_to<Control>(node)) {
            const bool visible = control->is_visible_in_tree();
            const bool disabled = control_disabled(control);
            if ((visible || req.include_hidden) && (!disabled || req.include_disabled)) {
                const Transform2D xform = control->get_global_transform_with_canvas();
                const Vector2 scale = xform.get_scale();
                const Vector2 size = control->get_size();
                proto::GameControlEntry e;
                e.path = to_std(String(control->get_path()));
                e.class_name = to_std(control->get_class());
                e.text = control_text(control);
                e.visible = visible;
                e.disabled = disabled;
                e.rect = {xform.get_origin().x, xform.get_origin().y, size.x * scale.x, size.y * scale.y};
                e.center = {xform.get_origin().x + size.x * scale.x / 2, xform.get_origin().y + size.y * scale.y / 2};
                switch (control->get_mouse_filter()) {
                case Control::MOUSE_FILTER_STOP:
                    e.mouse_filter = "stop";
                    break;
                case Control::MOUSE_FILTER_PASS:
                    e.mouse_filter = "pass";
                    break;
                default:
                    e.mouse_filter = "ignore";
                    break;
                }
                e.has_focus = control->has_focus();
                result.controls.push_back(std::move(e));
            }
        }
        for (int32_t i = 0; i < node->get_child_count(); ++i)
            walk(node->get_child(i));
    };
    walk(root);
    return result;
}

// ---------------------------------------------------------------------------
// Actions and performance

json XoGameAgent::op_actions(const proto::GameActionsRequest &req) const {
    proto::GameActionsResult result;
    Input *input = Input::get_singleton();
    const TypedArray<StringName> names = InputMap::get_singleton()->get_actions();
    for (int64_t i = 0; i < names.size(); ++i) {
        const StringName name = names[i];
        const bool pressed = input->is_action_pressed(name);
        if (!pressed && !req.all)
            continue;
        result.actions.push_back({to_std(String(name)), pressed, input->get_action_strength(name)});
    }
    return result;
}

json XoGameAgent::op_perf(const proto::GamePerfRequest &req) const {
    proto::GamePerfResult result;
    result.source = "game";
    result.frame = frame();
    result.monitors = game::collect_performance(req.monitors, result.unknown);
    return result;
}

/// The last frame of the game window as base64 PNG.
json XoGameAgent::op_screenshot() const {
    SceneTree *t = tree();
    if (t == nullptr)
        throw AgentError("the game has no scene tree yet");
    if (DisplayServer::get_singleton()->get_name() == String("headless"))
        throw AgentError("a headless game does not draw frames, so it has no screenshot");
    Ref<ViewportTexture> texture = t->get_root()->get_texture();
    Ref<Image> image = texture.is_valid() ? texture->get_image() : Ref<Image>();
    if (image.is_null() || image->is_empty())
        throw AgentError("the game window has no image yet");
    return {{"png", to_std(Marshalls::get_singleton()->raw_to_base64(image->save_png_to_buffer()))},
            {"width", image->get_width()},
            {"height", image->get_height()}};
}

// ---------------------------------------------------------------------------
// Input

namespace {

void apply_modifiers(InputEventWithModifiers *event, const std::vector<std::string> &modifiers,
                     std::vector<std::string> *warnings) {
    for (const auto &raw : modifiers) {
        std::string m = raw;
        for (char &c : m)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (m == "ctrl" || m == "control")
            event->set_ctrl_pressed(true);
        else if (m == "shift")
            event->set_shift_pressed(true);
        else if (m == "alt" || m == "option")
            event->set_alt_pressed(true);
        else if (m == "meta" || m == "cmd" || m == "command" || m == "super")
            event->set_meta_pressed(true);
        else if (warnings != nullptr)
            warnings->push_back("unknown modifier '" + raw + "'; use ctrl, shift, alt, meta");
    }
}

std::optional<MouseButton> mouse_button(const std::optional<std::string> &raw) {
    if (!raw)
        return std::nullopt;
    std::string n = *raw;
    for (char &c : n)
        c = c == '_' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (n == "left" || n == "l")
        return MOUSE_BUTTON_LEFT;
    if (n == "right" || n == "r")
        return MOUSE_BUTTON_RIGHT;
    if (n == "middle" || n == "m")
        return MOUSE_BUTTON_MIDDLE;
    if (n == "wheel-up")
        return MOUSE_BUTTON_WHEEL_UP;
    if (n == "wheel-down")
        return MOUSE_BUTTON_WHEEL_DOWN;
    if (n == "wheel-left")
        return MOUSE_BUTTON_WHEEL_LEFT;
    if (n == "wheel-right")
        return MOUSE_BUTTON_WHEEL_RIGHT;
    if (n == "x1" || n == "xbutton1")
        return MOUSE_BUTTON_XBUTTON1;
    if (n == "x2" || n == "xbutton2")
        return MOUSE_BUTTON_XBUTTON2;
    return std::nullopt;
}

BitField<MouseButtonMask> mouse_mask(MouseButton button) {
    switch (button) {
    case MOUSE_BUTTON_LEFT:
        return MOUSE_BUTTON_MASK_LEFT;
    case MOUSE_BUTTON_RIGHT:
        return MOUSE_BUTTON_MASK_RIGHT;
    case MOUSE_BUTTON_MIDDLE:
        return MOUSE_BUTTON_MASK_MIDDLE;
    default:
        return BitField<MouseButtonMask>(0);
    }
}

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

Vector2 XoGameAgent::position_for(const proto::GameInputEvent &event) const {
    if (event.x && event.y)
        return Vector2(static_cast<real_t>(*event.x), static_cast<real_t>(*event.y));
    if (last_mouse_)
        return *last_mouse_;
    SceneTree *t = tree();
    const Vector2 size = t != nullptr ? t->get_root()->get_visible_rect().size : Vector2();
    return size / 2;
}

void XoGameAgent::deliver_motion(Vector2 position, Vector2 relative, const std::vector<std::string> &modifiers) {
    Ref<InputEventMouseMotion> event;
    event.instantiate();
    event->set_position(position);
    event->set_global_position(position);
    event->set_relative(relative);
    event->set_screen_relative(relative);
    apply_modifiers(event.ptr(), modifiers, nullptr);
    Input::get_singleton()->parse_input_event(event);
    last_mouse_ = position;
}

int XoGameAgent::deliver(const proto::GameInputEvent &step, bool pressed, std::vector<std::string> &warnings) {
    Input *input = Input::get_singleton();
    if (step.kind == "key") {
        if (!step.key || step.key->empty()) {
            warnings.push_back("key step without a key name");
            return 0;
        }
        const std::string &name = *step.key;
        const Key code = OS::get_singleton()->find_keycode_from_string(to_godot(name));
        if (code == KEY_NONE) {
            warnings.push_back("unknown key '" + name + "'");
            return 0;
        }
        Ref<InputEventKey> event;
        event.instantiate();
        event->set_keycode(code);
        event->set_physical_keycode(code);
        event->set_pressed(pressed);
        const String text = to_godot(name);
        if (text.length() == 1) {
            const bool shifted = std::any_of(step.modifiers.begin(), step.modifiers.end(),
                                             [](const std::string &m) { return lower(m) == "shift"; });
            const String cased = shifted ? text.to_upper() : text.to_lower();
            event->set_unicode(cased.unicode_at(0));
        } else if (code == KEY_SPACE) {
            event->set_unicode(32);
        }
        apply_modifiers(event.ptr(), step.modifiers, &warnings);
        input->parse_input_event(event);
        return 1;
    }
    if (step.kind == "mouse_button") {
        const auto button = mouse_button(step.button);
        if (!button) {
            warnings.push_back("unknown mouse button '" + step.button.value_or("") + "'");
            return 0;
        }
        const Vector2 at = position_for(step);
        if (!last_mouse_ || *last_mouse_ != at)
            deliver_motion(at, at - last_mouse_.value_or(at), step.modifiers);
        Ref<InputEventMouseButton> event;
        event.instantiate();
        event->set_button_index(*button);
        event->set_position(at);
        event->set_global_position(at);
        event->set_pressed(pressed);
        event->set_double_click(step.double_click);
        if (pressed)
            event->set_button_mask(mouse_mask(*button));
        apply_modifiers(event.ptr(), step.modifiers, &warnings);
        input->parse_input_event(event);
        return 1;
    }
    if (step.kind == "mouse_motion") {
        Vector2 at;
        if (step.x || step.y) {
            at = position_for(step);
        } else {
            const Vector2 base = last_mouse_.value_or(position_for(step));
            at = Vector2(base.x + static_cast<real_t>(step.rel_x.value_or(0)),
                         base.y + static_cast<real_t>(step.rel_y.value_or(0)));
        }
        const Vector2 previous = last_mouse_.value_or(at);
        const Vector2 relative(step.rel_x ? static_cast<real_t>(*step.rel_x) : at.x - previous.x,
                               step.rel_y ? static_cast<real_t>(*step.rel_y) : at.y - previous.y);
        deliver_motion(at, relative, step.modifiers);
        return 1;
    }
    if (step.kind == "joy_button") {
        if (!step.joy_button || *step.joy_button < 0 || *step.joy_button >= JOY_BUTTON_SDL_MAX) {
            warnings.push_back("unknown joypad button " + (step.joy_button ? std::to_string(*step.joy_button) : ""));
            return 0;
        }
        Ref<InputEventJoypadButton> event;
        event.instantiate();
        event->set_button_index(static_cast<JoyButton>(*step.joy_button));
        event->set_pressed(pressed);
        event->set_device(static_cast<int32_t>(step.device.value_or(0)));
        input->parse_input_event(event);
        return 1;
    }
    if (step.kind == "joy_axis") {
        if (!step.axis || *step.axis < 0 || *step.axis >= JOY_AXIS_SDL_MAX) {
            warnings.push_back("unknown joypad axis " + (step.axis ? std::to_string(*step.axis) : ""));
            return 0;
        }
        Ref<InputEventJoypadMotion> event;
        event.instantiate();
        event->set_axis(static_cast<JoyAxis>(*step.axis));
        event->set_axis_value(static_cast<float>(step.value.value_or(0)));
        event->set_device(static_cast<int32_t>(step.device.value_or(0)));
        input->parse_input_event(event);
        return 1;
    }
    if (step.kind == "action") {
        if (!step.action || step.action->empty()) {
            warnings.push_back("action step without an action name");
            return 0;
        }
        const StringName action = to_godot(*step.action);
        if (!InputMap::get_singleton()->has_action(action)) {
            warnings.push_back("unknown input action '" + *step.action + "'");
            return 0;
        }
        const float strength = static_cast<float>(step.strength.value_or(1.0));
        if (pressed)
            input->action_press(action, strength);
        else
            input->action_release(action);
        Ref<InputEventAction> event;
        event.instantiate();
        event->set_action(action);
        event->set_pressed(pressed);
        event->set_strength(strength);
        input->parse_input_event(event);
        return 1;
    }
    warnings.push_back("unknown input kind '" + step.kind + "'");
    return 0;
}

void XoGameAgent::op_input(std::int64_t id, const proto::GameInputRequest &req) {
    if (tree() == nullptr)
        throw AgentError("the game has no scene tree yet");
    const std::int64_t wait_frames = std::clamp<std::int64_t>(req.wait_frames, 0, 1000000);
    // Key events go through process_frame, so _process can see
    // is_action_just_pressed in that same frame.
    const bool immediate = wait_frames == 0 && std::all_of(req.events.begin(), req.events.end(), [](const auto &e) {
                               return e.frame <= 0 && !e.tap && e.kind != "key";
                           });
    if (immediate) {
        proto::GameInputResult result;
        for (const auto &event : req.events)
            result.delivered += deliver(event, event.pressed.value_or(true), result.warnings);
        Input::get_singleton()->flush_buffered_events();
        result.start_frame = result.end_frame = frame();
        reply(id, result);
        return;
    }
    if (stalled())
        throw AgentError(kPausedAtBreak);
    ensure_frame_hook();
    const std::int64_t start = frame() + 1;
    auto batch = std::make_shared<InputBatch>();
    batch->id = id;
    batch->start_frame = start;
    const game::InputSchedule plan = game::schedule_input(req.events, wait_frames);
    for (std::size_t i = 0; i < req.events.size(); ++i) {
        const proto::GameInputEvent &event = req.events[i];
        const std::int64_t at = start + plan.frames[i];
        if (event.tap) {
            schedule(at, [this, batch, event] { batch->delivered += deliver(event, true, batch->warnings); });
            schedule(at + 1, [this, batch, event] { batch->delivered += deliver(event, false, batch->warnings); });
        } else {
            schedule(at, [this, batch, event] {
                batch->delivered += deliver(event, event.pressed.value_or(true), batch->warnings);
            });
        }
    }
    batch->end_frame = start + plan.end_frame;
    schedule(batch->end_frame, [this, batch] {
        proto::GameInputResult result;
        result.delivered = batch->delivered;
        result.start_frame = batch->start_frame;
        result.end_frame = batch->end_frame;
        result.warnings = batch->warnings;
        reply(batch->id, result);
    });
}

// ---------------------------------------------------------------------------
// Eval

void XoGameAgent::op_eval(std::int64_t id, const proto::GameEvalRequest &req) {
    const std::uint64_t start = Time::get_singleton()->get_ticks_msec();
    const std::string mode = req.mode.empty() ? "expression" : req.mode;
    // The editor checks that the source compiles first: a parse error here
    // stops the game in the debugger.
    Ref<GDScript> script;
    script.instantiate();
    script->set_source_code(to_godot(game::wrap_eval_source(mode, req.code)));
    const Error rc = script->reload();
    if (rc != OK)
        throw AgentError("GDScript compile error (" + std::to_string(rc) + ")");
    const Variant instance = script->call("new");
    Object *object = instance;
    if (object == nullptr)
        throw AgentError("could not instantiate the evaluation script");
    if (SceneTree *t = tree()) {
        object->set("tree", t);
        object->set("root", t->get_root());
    }
    if (!object->has_method("_run"))
        throw AgentError("the evaluation script has no _run() function");
    const Variant result = object->call("_run");
    Object *state = result.get_type() == Variant::OBJECT ? static_cast<Object *>(result) : nullptr;
    if (state == nullptr || state->get_class() != String("GDScriptFunctionState")) {
        reply_eval(id, result, false, start, mode);
        return;
    }
    // A coroutine that used await: its `completed` signal has the value.
    if (stalled())
        throw AgentError(kPausedAtBreak);
    ensure_frame_hook();
    // 0 or less means the default, the same as in the editor.
    const std::int64_t requested = req.target.timeout_ms.value_or(0);
    const std::int64_t timeout =
        requested > 0 ? std::min<std::int64_t>(requested, 86400000) : game::kDefaultEvalTimeoutMs;
    PendingEval pending;
    pending.instance = instance;
    pending.state = result;
    pending.start_msec = start;
    pending.deadline_msec = start + static_cast<std::uint64_t>(timeout);
    pending.mode = mode;
    pending_evals_[id] = pending;
    state->connect("completed", callable_mp(this, &XoGameAgent::on_eval_completed).bind(id),
                   Object::CONNECT_ONE_SHOT);
}

void XoGameAgent::on_eval_completed(const Variant &value, std::int64_t id) {
    auto it = pending_evals_.find(id);
    if (it == pending_evals_.end())
        return;
    const PendingEval finished = it->second;
    pending_evals_.erase(it);
    reply_eval(id, value, true, finished.start_msec, finished.mode);
}

void XoGameAgent::reply_eval(std::int64_t id, const Variant &value, bool awaited, std::uint64_t start_msec,
                             const std::string &mode) {
    proto::GameEvalResult result;
    result.mode = mode;
    result.result = game::variant_string(value, game::kMaxEvalResultLength);
    result.result_type = game::variant_type_name(value);
    result.awaited = awaited;
    result.duration_ms = static_cast<std::int64_t>(Time::get_singleton()->get_ticks_msec() - start_msec);
    reply(id, result);
}

} // namespace xo
