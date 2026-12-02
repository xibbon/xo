// inputmap requests (port of Xogot/Mac/XogotRemoteControl+InputMap.swift).
//
// The actions are the `input/<action>` project settings. Each change is one
// undoable editor action (in the global history) that sets or clears the
// setting, refreshes the Input Map panel when the editor has it, and saves
// project.godot. The undo also saves project.godot.
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/input_event_joypad_button.hpp>
#include <godot_cpp/classes/input_event_joypad_motion.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_with_modifiers.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

const std::string kInputPrefix = "input/";

ProjectSettings *settings() { return ProjectSettings::get_singleton(); }

String setting_name(const std::string &action) { return to_godot(kInputPrefix + action); }

std::vector<std::string> action_names() {
    std::vector<std::string> names;
    const TypedArray<Dictionary> list = settings()->get_property_list();
    for (int64_t i = 0; i < list.size(); ++i) {
        const std::string name = to_std(String(Dictionary(list[i])["name"]));
        if (name.rfind(kInputPrefix, 0) == 0 && name.size() > kInputPrefix.size())
            names.push_back(name.substr(kInputPrefix.size()));
    }
    return names;
}

/// The setting of an action, or nullopt when there is no such action.
std::optional<Dictionary> action_dictionary(const std::string &action) {
    const String name = setting_name(action);
    if (!settings()->has_setting(name))
        return std::nullopt;
    const Variant value = settings()->get_setting_with_override(StringName(name));
    if (value.get_type() != Variant::DICTIONARY)
        return std::nullopt;
    return Dictionary(value);
}

std::vector<Ref<InputEvent>> action_events(const Dictionary &d) {
    std::vector<Ref<InputEvent>> events;
    const Array array = d.get("events", Array());
    for (int64_t i = 0; i < array.size(); ++i) {
        Ref<InputEvent> event = array[i];
        if (event.is_valid())
            events.push_back(event);
    }
    return events;
}

double action_deadzone(const Dictionary &d) {
    const Variant v = d.get("deadzone", Variant());
    return v.get_type() == Variant::FLOAT || v.get_type() == Variant::INT ? double(v) : 0.5;
}

/// A built-in action (ui_*) has a default value in the project settings; a
/// user action has none. Xogot asks InputMap for its presets instead.
bool is_builtin(const std::string &action) {
    return settings()->property_get_revert(StringName(setting_name(action))).get_type() != Variant::NIL;
}

std::vector<std::string> modifier_names(const InputEventWithModifiers *event) {
    std::vector<std::string> out;
    if (event->is_ctrl_pressed())
        out.push_back("ctrl");
    if (event->is_shift_pressed())
        out.push_back("shift");
    if (event->is_alt_pressed())
        out.push_back("alt");
    if (event->is_meta_pressed())
        out.push_back("meta");
    return out;
}

std::optional<MouseButton> mouse_button_named(const std::string &raw) {
    std::string name = to_std(to_godot(raw).to_lower().replace("_", "-"));
    static const std::map<std::string, MouseButton> names = {
        {"left", MOUSE_BUTTON_LEFT},           {"l", MOUSE_BUTTON_LEFT},
        {"right", MOUSE_BUTTON_RIGHT},         {"r", MOUSE_BUTTON_RIGHT},
        {"middle", MOUSE_BUTTON_MIDDLE},       {"m", MOUSE_BUTTON_MIDDLE},
        {"wheel-up", MOUSE_BUTTON_WHEEL_UP},   {"wheel-down", MOUSE_BUTTON_WHEEL_DOWN},
        {"wheel-left", MOUSE_BUTTON_WHEEL_LEFT}, {"wheel-right", MOUSE_BUTTON_WHEEL_RIGHT},
        {"x1", MOUSE_BUTTON_XBUTTON1},         {"xbutton1", MOUSE_BUTTON_XBUTTON1},
        {"x2", MOUSE_BUTTON_XBUTTON2},         {"xbutton2", MOUSE_BUTTON_XBUTTON2}};
    auto it = names.find(name);
    if (it == names.end())
        return std::nullopt;
    return it->second;
}

std::string mouse_button_name(MouseButton button) {
    switch (button) {
    case MOUSE_BUTTON_LEFT:
        return "left";
    case MOUSE_BUTTON_RIGHT:
        return "right";
    case MOUSE_BUTTON_MIDDLE:
        return "middle";
    case MOUSE_BUTTON_WHEEL_UP:
        return "wheel-up";
    case MOUSE_BUTTON_WHEEL_DOWN:
        return "wheel-down";
    case MOUSE_BUTTON_WHEEL_LEFT:
        return "wheel-left";
    case MOUSE_BUTTON_WHEEL_RIGHT:
        return "wheel-right";
    case MOUSE_BUTTON_XBUTTON1:
        return "x1";
    case MOUSE_BUTTON_XBUTTON2:
        return "x2";
    default:
        return "none";
    }
}

std::string keycode_string(Key key) { return to_std(OS::get_singleton()->get_keycode_string(key)); }

/// inputMapSerialize.
proto::InputMapEvent serialize(const Ref<InputEvent> &event) {
    proto::InputMapEvent r;
    if (auto *key = Object::cast_to<InputEventKey>(event.ptr())) {
        r.type = "key";
        if (key->get_keycode() != KEY_NONE) {
            r.key = keycode_string(key->get_keycode());
            r.key_mode = "keycode";
        } else if (key->get_physical_keycode() != KEY_NONE) {
            r.key = keycode_string(key->get_physical_keycode());
            r.key_mode = "physical";
        } else if (key->get_key_label() != KEY_NONE) {
            r.key = keycode_string(key->get_key_label());
            r.key_mode = "label";
        }
        r.modifiers = modifier_names(key);
    } else if (auto *mouse = Object::cast_to<InputEventMouseButton>(event.ptr())) {
        r.type = "mouse_button";
        r.button = mouse_button_name(mouse->get_button_index());
        r.modifiers = modifier_names(mouse);
    } else if (auto *joy = Object::cast_to<InputEventJoypadButton>(event.ptr())) {
        r.type = "joy_button";
        r.joy_button = int64_t(joy->get_button_index());
    } else if (auto *motion = Object::cast_to<InputEventJoypadMotion>(event.ptr())) {
        r.type = "joy_axis";
        r.axis = int64_t(motion->get_axis());
        r.axis_value = motion->get_axis_value();
    } else {
        r.type = "key";
    }
    r.device = event->get_device();
    r.description = to_std(event->as_text());
    return r;
}

proto::InputMapAction action_info(const std::string &name) {
    const auto d = action_dictionary(name);
    if (!d)
        fail("Unknown input action: " + name);
    proto::InputMapAction a;
    a.name = name;
    a.deadzone = action_deadzone(*d);
    a.builtin = is_builtin(name);
    for (const auto &event : action_events(*d))
        a.events.push_back(serialize(event));
    return a;
}

void apply_modifiers(InputEventWithModifiers *event, const std::vector<std::string> &modifiers) {
    for (const std::string &raw : modifiers) {
        const std::string m = to_std(to_godot(raw).to_lower());
        if (m == "ctrl" || m == "control")
            event->set_ctrl_pressed(true);
        else if (m == "shift")
            event->set_shift_pressed(true);
        else if (m == "alt" || m == "option")
            event->set_alt_pressed(true);
        else if (m == "meta" || m == "cmd" || m == "command" || m == "super")
            event->set_meta_pressed(true);
        else
            fail("Unknown modifier '" + raw + "'; use ctrl, shift, alt, meta");
    }
}

/// inputMapMakeEvent.
Ref<InputEvent> make_event(const proto::InputMapEvent &spec) {
    Ref<InputEvent> event;
    if (spec.type == "key") {
        if (!spec.key || spec.key->empty())
            fail("A key binding needs a key name");
        const Key code = OS::get_singleton()->find_keycode_from_string(to_godot(*spec.key));
        if (code == KEY_NONE)
            fail("Unknown key '" + *spec.key + "'");
        Ref<InputEventKey> key;
        key.instantiate();
        const std::string mode = spec.key_mode.value_or("physical");
        if (mode == "keycode")
            key->set_keycode(code);
        else if (mode == "label")
            key->set_key_label(code);
        else
            key->set_physical_keycode(code);
        apply_modifiers(key.ptr(), spec.modifiers);
        event = key;
    } else if (spec.type == "mouse_button") {
        const auto button = mouse_button_named(spec.button.value_or(""));
        if (!button)
            fail("Unknown mouse button '" + spec.button.value_or("") + "'");
        Ref<InputEventMouseButton> mouse;
        mouse.instantiate();
        mouse->set_button_index(*button);
        apply_modifiers(mouse.ptr(), spec.modifiers);
        event = mouse;
    } else if (spec.type == "joy_button") {
        if (!spec.joy_button || *spec.joy_button < 0 || *spec.joy_button >= JOY_BUTTON_MAX)
            fail("Unknown joypad button " + (spec.joy_button ? std::to_string(*spec.joy_button) : std::string()));
        Ref<InputEventJoypadButton> joy;
        joy.instantiate();
        joy->set_button_index(JoyButton(*spec.joy_button));
        event = joy;
    } else if (spec.type == "joy_axis") {
        if (!spec.axis || *spec.axis < 0 || *spec.axis >= JOY_AXIS_MAX)
            fail("Unknown joypad axis " + (spec.axis ? std::to_string(*spec.axis) : std::string()));
        Ref<InputEventJoypadMotion> motion;
        motion.instantiate();
        motion->set_axis(JoyAxis(*spec.axis));
        motion->set_axis_value(spec.axis_value.value_or(1.0));
        event = motion;
    } else {
        fail("Unknown binding type '" + spec.type + "'");
    }
    event->set_device(int32_t(std::clamp<int64_t>(spec.device, INT32_MIN, INT32_MAX)));
    return event;
}

Dictionary make_dictionary(const std::vector<Ref<InputEvent>> &events, double deadzone) {
    Array array;
    for (const auto &e : events)
        array.push_back(e);
    Dictionary d;
    d["deadzone"] = deadzone;
    d["events"] = array;
    return d;
}

void add_editor_refresh(UndoAction &action) {
    Control *base = EditorInterface::get_singleton()->get_base_control();
    if (base == nullptr)
        return;
    TypedArray<Node> found = base->find_children("*", "ProjectSettingsEditor", true, false);
    Node *editor = found.is_empty() ? nullptr : Object::cast_to<Node>(found[0]);
    if (has_method(editor, "_update_action_map_editor")) {
        action->add_do_method(editor, "_update_action_map_editor");
        action->add_undo_method(editor, "_update_action_map_editor");
    }
}

/// The do method saves project.godot but ignores the result, so save again and
/// report an error when project.godot cannot be written.
void save_project_settings() {
    const Error error = settings()->save();
    if (error != OK)
        fail("Could not save project settings: " + std::to_string(int(error)));
}

/// inputMapCommit: one undoable action that sets (or clears) the setting of an action.
void commit(const std::string &action_name, const std::string &undo_name, const std::optional<Dictionary> &new_value,
            const std::optional<Dictionary> &old_value) {
    const String name = setting_name(action_name);
    UndoAction action(undo_name, settings());
    if (new_value)
        action->add_do_method(settings(), "set", name, *new_value);
    else
        action->add_do_method(settings(), "clear", name);
    if (old_value)
        action->add_undo_method(settings(), "set", name, *old_value);
    else
        action->add_undo_method(settings(), "clear", name);
    add_editor_refresh(action);
    action->add_do_method(settings(), "save");
    action->add_undo_method(settings(), "save");
    action.commit();
    save_project_settings();
}

std::string validated_name(const std::string &name) {
    const std::string t = trim(name);
    if (t.empty() || t.find('/') != std::string::npos || t.find('=') != std::string::npos)
        fail("Invalid input action name '" + name + "'");
    return t;
}

void check_deadzone(double deadzone) {
    if (!(deadzone >= 0.0 && deadzone <= 1.0))
        fail("Deadzone must be between 0 and 1");
}

bool same_binding(const Ref<InputEvent> &a, const Ref<InputEvent> &b) { return a->is_match(b, true); }

// ---------------------------------------------------------------------------
// Handlers

proto::InputMapListResult list_actions(const proto::InputMapListRequest &req) {
    proto::InputMapListResult r;
    for (const std::string &name : action_names()) {
        proto::InputMapAction action = action_info(name);
        if (action.builtin && !req.include_builtin)
            continue;
        r.actions.push_back(std::move(action));
    }
    return r;
}

proto::InputMapActionResult add_action(const proto::InputMapActionAddRequest &req) {
    const std::string name = validated_name(req.name);
    if (req.deadzone)
        check_deadzone(*req.deadzone);
    if (action_dictionary(name)) {
        if (!req.ensure)
            fail("Input action '" + name + "' already exists");
        return {action_info(name), false};
    }
    commit(name, "Add Input Action", make_dictionary({}, req.deadzone.value_or(0.5)), std::nullopt);
    return {action_info(name), true};
}

proto::InputMapRemoveResult remove_action(const proto::InputMapActionNameRequest &req) {
    const std::string name = validated_name(req.name);
    const auto old = action_dictionary(name);
    if (!old)
        return {name, false};
    commit(name, "Erase Input Action", std::nullopt, old);
    return {name, true};
}

/// GameState.renameAction: keeps the bindings and the order of the action.
proto::InputMapActionResult rename_action(const proto::InputMapActionRenameRequest &req) {
    const std::string name = validated_name(req.name);
    const std::string new_name = validated_name(req.new_name);
    const auto old = action_dictionary(name);
    if (!old)
        fail("Unknown input action: " + name);
    const String old_key = setting_name(name);
    const String new_key = setting_name(new_name);
    if (settings()->has_setting(new_key))
        fail("Input action '" + new_name + "' already exists");
    const int32_t order = settings()->get_order(old_key);

    UndoAction action("Rename Input Action", settings());
    action->add_do_method(settings(), "clear", old_key);
    action->add_do_method(settings(), "set", new_key, *old);
    action->add_do_method(settings(), "set_order", new_key, order);
    action->add_undo_method(settings(), "clear", new_key);
    action->add_undo_method(settings(), "set", old_key, *old);
    action->add_undo_method(settings(), "set_order", old_key, order);
    add_editor_refresh(action);
    action->add_do_method(settings(), "save");
    action->add_undo_method(settings(), "save");
    action.commit();
    save_project_settings();
    return {action_info(new_name), true};
}

proto::InputMapActionResult set_deadzone(const proto::InputMapDeadzoneRequest &req) {
    const std::string name = validated_name(req.name);
    const auto old = action_dictionary(name);
    if (!old)
        fail("Unknown input action: " + name);
    check_deadzone(req.deadzone);
    const Variant current = old->get("deadzone", Variant());
    if ((current.get_type() == Variant::FLOAT || current.get_type() == Variant::INT) && double(current) == req.deadzone)
        return {action_info(name), false};
    commit(name, "Change Action deadzone", make_dictionary(action_events(*old), req.deadzone), old);
    return {action_info(name), true};
}

proto::InputMapActionResult bind_event(const proto::InputMapBindRequest &req) {
    const std::string name = validated_name(req.name);
    const auto old = action_dictionary(name);
    if (!old)
        fail("Unknown input action: " + name + "; create it with `xo inputmap add`");
    const Ref<InputEvent> event = make_event(req.event);
    std::vector<Ref<InputEvent>> events = action_events(*old);
    for (const auto &e : events) {
        if (same_binding(e, event) && e->get_device() == event->get_device()) {
            if (!req.ensure)
                fail("'" + name + "' already has this binding (" + to_std(event->as_text()) + ")");
            return {action_info(name), false};
        }
    }
    events.push_back(event);
    commit(name, "Change Input Action Event(s)", make_dictionary(events, action_deadzone(*old)), old);
    return {action_info(name), true};
}

proto::InputMapActionResult unbind_event(const proto::InputMapUnbindRequest &req) {
    const std::string name = validated_name(req.name);
    const auto old = action_dictionary(name);
    if (!old)
        fail("Unknown input action: " + name);
    const std::vector<Ref<InputEvent>> events = action_events(*old);
    std::vector<Ref<InputEvent>> kept = events;
    if (req.all) {
        kept.clear();
    } else if (req.index) {
        const int64_t index = *req.index;
        if (index < 0 || index >= int64_t(events.size()))
            fail("'" + name + "' has no binding at index " + std::to_string(index));
        kept.erase(kept.begin() + index);
    } else if (req.event) {
        const Ref<InputEvent> target = make_event(*req.event);
        kept.clear();
        for (const auto &e : events) {
            const bool match =
                same_binding(e, target) && (e->get_device() == target->get_device() || target->get_device() == -1);
            if (!match)
                kept.push_back(e);
        }
    } else {
        fail("Specify a binding to remove: --index, --all, or an event");
    }
    if (kept.size() == events.size())
        return {action_info(name), false};
    commit(name, "Change Input Action Event(s)", make_dictionary(kept, action_deadzone(*old)), old);
    return {action_info(name), true};
}

} // namespace

void register_inputmap_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::inputMapList>(list_actions);
    d.on<proto::method::inputMapActionAdd>(add_action);
    d.on<proto::method::inputMapActionRemove>(remove_action);
    d.on<proto::method::inputMapActionRename>(rename_action);
    d.on<proto::method::inputMapDeadzone>(set_deadzone);
    d.on<proto::method::inputMapBind>(bind_event);
    d.on<proto::method::inputMapUnbind>(unbind_event);
}

} // namespace xo
