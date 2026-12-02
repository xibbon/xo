// inputmap verbs (port of CommandsXo/xoCmdInputMap.swift).
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

/// XogotInputMapAction.xoOutputFields.
Fields action_fields(const json &a) {
    std::string events;
    int index = 0;
    for (const auto &e : a.value("events", json::array())) {
        const std::string text = e.contains("description") && e["description"].is_string()
                                     ? e["description"].get<std::string>()
                                     : e.value("type", "");
        events += (events.empty() ? "" : "; ") + ("[" + std::to_string(index++) + "] ") + text;
    }
    Fields f = fields_of(a, {"name", "deadzone", "builtin"});
    f.emplace_back("events", events);
    return f;
}

/// printInputMapAction: JSON prints the whole reply, the tables print the action.
void print_action_result(const json &r) {
    if (options().format() == OutputFormat::Json) {
        print_json(r);
        return;
    }
    const json action = r.value("action", json::object());
    print_object(action, action_fields(action));
}

/// InputMapEventOptions: the options that describe one binding.
struct EventOptions {
    std::optional<std::string> key;
    bool keycode = false;
    bool label = false;
    std::optional<std::string> modifiers;
    std::optional<std::string> mouse;
    std::optional<int> joy_button;
    std::optional<int> joy_axis;
    std::optional<double> value;
    int device = -1;

    bool has_any() const { return key || mouse || joy_button || joy_axis; }

    void validate_exactly_one() const {
        const int count = int(bool(key)) + int(bool(mouse)) + int(bool(joy_button)) + int(bool(joy_axis));
        if (count != 1)
            throw XoError("Specify exactly one of --key, --mouse, --joy-button, or --joy-axis.", exit_code::Usage);
        if (keycode && label)
            throw XoError("--keycode and --label are mutually exclusive.", exit_code::Usage);
    }

    proto::InputMapEvent build() const {
        std::vector<std::string> modifier_list;
        if (modifiers) {
            std::size_t start = 0;
            while (start <= modifiers->size()) {
                const std::size_t comma = modifiers->find(',', start);
                std::string part =
                    modifiers->substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                const auto b = part.find_first_not_of(" \t");
                const auto e = part.find_last_not_of(" \t");
                if (b != std::string::npos)
                    modifier_list.push_back(part.substr(b, e - b + 1));
                if (comma == std::string::npos)
                    break;
                start = comma + 1;
            }
        }
        proto::InputMapEvent event;
        if (key) {
            event.type = "key";
            event.key = *key;
            event.key_mode = keycode ? "keycode" : (label ? "label" : "physical");
            event.modifiers = modifier_list;
        } else if (mouse) {
            event.type = "mouse_button";
            event.button = *mouse;
            event.modifiers = modifier_list;
        } else if (joy_button) {
            event.type = "joy_button";
            event.joy_button = *joy_button;
        } else if (joy_axis) {
            event.type = "joy_axis";
            event.axis = *joy_axis;
            event.axis_value = value.value_or(1.0);
        } else {
            throw XoError("Specify a binding.", exit_code::Usage);
        }
        event.device = device;
        return event;
    }
};

void add_event_options(CLI::App *cmd, EventOptions &e) {
    cmd->add_option("--key", e.key, "Key name as Godot spells it: A, Space, Escape, F1, ...");
    cmd->add_flag("--keycode", e.keycode, "Bind the key by keycode (Latin layout equivalent) instead of physical position.");
    cmd->add_flag("--label", e.label, "Bind the key by its label (unicode, layout dependent).");
    cmd->add_option("--mods,--modifiers", e.modifiers, "Comma-separated modifiers: ctrl, shift, alt, meta.");
    cmd->add_option("--mouse", e.mouse,
                    "Mouse button: left, right, middle, wheel-up, wheel-down, wheel-left, wheel-right, x1, x2.");
    cmd->add_option("--joy-button", e.joy_button, "JoyButton index (0 = A/Cross, 1 = B/Circle, ...).");
    cmd->add_option("--joy-axis", e.joy_axis, "JoyAxis index (0 = left X, 1 = left Y, ...).");
    cmd->add_option("--value", e.value, "Axis direction for --joy-axis: 1 or -1 (default 1).");
    cmd->add_option("--device", e.device, "Device id; -1 (default) matches every device.");
}

} // namespace

void add_inputmap_commands(CLI::App &app) {
    auto *inputmap = app.add_subcommand("inputmap", "Project InputMap actions and their key, mouse, and gamepad bindings.");
    inputmap->footer("Each change is one undoable editor action, and it saves project.godot.");
    inputmap->require_subcommand(1);

    // list
    auto include_builtin = std::make_shared<bool>(false);
    auto *list = inputmap->add_subcommand("list", "List user-defined actions and their bindings.");
    list->add_flag("--include-builtin", *include_builtin, "Include Godot's built-in ui_* actions.");
    list->callback([include_builtin] {
        proto::InputMapListRequest req;
        req.include_builtin = *include_builtin;
        const json r = call<proto::method::inputMapList>(req);
        const json actions = r.value("actions", json::array());
        std::vector<Fields> rows;
        for (const auto &a : actions)
            rows.push_back(action_fields(a));
        print_list(actions, rows);
    });

    // add
    struct AddArgs {
        std::string name;
        std::optional<double> deadzone;
        bool ensure = false;
    };
    auto add_args = std::make_shared<AddArgs>();
    auto *add = inputmap->add_subcommand("add", "Create an action.");
    add->add_option("name", add_args->name, "Action name, such as jump.")->required();
    add->add_option("--deadzone", add_args->deadzone, "Analog dead zone from 0 to 1 (default 0.5).");
    add->add_flag("--ensure", add_args->ensure, "Succeed without changes when the action already exists.");
    add->callback([add_args] {
        proto::InputMapActionAddRequest req;
        req.name = add_args->name;
        req.deadzone = add_args->deadzone;
        req.ensure = add_args->ensure;
        print_action_result(call<proto::method::inputMapActionAdd>(req));
    });

    // remove
    auto remove_name = std::make_shared<std::string>();
    auto *remove = inputmap->add_subcommand("remove", "Delete an action and all its bindings.");
    remove->add_option("name", *remove_name, "Action name.")->required();
    remove->callback([remove_name] {
        proto::InputMapActionNameRequest req;
        req.name = *remove_name;
        const json r = call<proto::method::inputMapActionRemove>(req);
        print_object(r, fields_of(r, {"name", "removed"}));
    });

    // rename
    auto rename_args = std::make_shared<std::pair<std::string, std::string>>();
    auto *rename = inputmap->add_subcommand("rename", "Rename an action, keeping its bindings.");
    rename->add_option("name", rename_args->first, "Current action name.")->required();
    rename->add_option("new-name", rename_args->second, "New action name.")->required();
    rename->callback([rename_args] {
        proto::InputMapActionRenameRequest req;
        req.name = rename_args->first;
        req.new_name = rename_args->second;
        print_action_result(call<proto::method::inputMapActionRename>(req));
    });

    // deadzone
    auto dz_args = std::make_shared<std::pair<std::string, double>>();
    auto *deadzone = inputmap->add_subcommand("deadzone", "Set an action's analog dead zone.");
    deadzone->add_option("name", dz_args->first, "Action name.")->required();
    deadzone->add_option("deadzone", dz_args->second, "Dead zone from 0 to 1.")->required();
    deadzone->callback([dz_args] {
        proto::InputMapDeadzoneRequest req;
        req.name = dz_args->first;
        req.deadzone = dz_args->second;
        print_action_result(call<proto::method::inputMapDeadzone>(req));
    });

    // bind
    struct BindArgs {
        std::string name;
        EventOptions event;
        bool ensure = false;
    };
    auto bind_args = std::make_shared<BindArgs>();
    auto *bind = inputmap->add_subcommand("bind", "Add a key, mouse button, gamepad button, or gamepad axis binding.");
    bind->footer("Examples: `bind jump --key Space`, `bind fire --mouse left`, `bind jump --joy-button 0`, "
                 "`bind move_right --joy-axis 0 --value 1`, `bind save --key S --mods ctrl --keycode`.");
    bind->add_option("name", bind_args->name, "Action name.")->required();
    add_event_options(bind, bind_args->event);
    bind->add_flag("--ensure", bind_args->ensure, "Succeed without changes when the binding already exists.");
    bind->callback([bind_args] {
        bind_args->event.validate_exactly_one();
        proto::InputMapBindRequest req;
        req.name = bind_args->name;
        req.event = bind_args->event.build();
        req.ensure = bind_args->ensure;
        print_action_result(call<proto::method::inputMapBind>(req));
    });

    // unbind
    struct UnbindArgs {
        std::string name;
        EventOptions event;
        std::optional<int> index;
        bool all = false;
    };
    auto unbind_args = std::make_shared<UnbindArgs>();
    auto *unbind = inputmap->add_subcommand("unbind", "Remove a binding by event, by index, or all of them.");
    unbind->add_option("name", unbind_args->name, "Action name.")->required();
    add_event_options(unbind, unbind_args->event);
    unbind->add_option("--index", unbind_args->index, "Index of the binding as listed by `inputmap list`.");
    unbind->add_flag("--all", unbind_args->all, "Remove every binding.");
    unbind->callback([unbind_args] {
        const bool has_event = unbind_args->event.has_any();
        const int modes = int(has_event) + int(bool(unbind_args->index)) + int(unbind_args->all);
        if (modes != 1)
            throw XoError("Specify exactly one of an event, --index, or --all.", exit_code::Usage);
        if (has_event)
            unbind_args->event.validate_exactly_one();
        proto::InputMapUnbindRequest req;
        req.name = unbind_args->name;
        if (has_event)
            req.event = unbind_args->event.build();
        req.index = unbind_args->index;
        req.all = unbind_args->all;
        print_action_result(call<proto::method::inputMapUnbind>(req));
    });
}

} // namespace xo::cli
