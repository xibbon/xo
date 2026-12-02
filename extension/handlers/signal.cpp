// signal requests (port of listSignals, connectSignal and disconnectSignal in
// Xogot/Mac/XogotRemoteControl.swift).
//
// Connect and disconnect are one undoable action each, the same as the Node
// dock: they call connect/disconnect on the source node with a persistent
// connection, so the scene saves it. The Node dock and the scene tree are
// refreshed through their bound update_tree methods when the editor has them.
#include <algorithm>
#include <set>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/variant/callable.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

/// normalizedNodePath with no default: the trimmed path.
std::string normalized_path(const std::string &path) { return trim(path); }

/// XPropInfo.getUserVisibleName.
std::string user_visible_type(const Dictionary &info) {
    const auto type = static_cast<Variant::Type>(int64_t(info.get("type", 0)));
    const String class_name = info.get("class_name", "");
    const int64_t usage = info.get("usage", 0);
    const int64_t hint = info.get("hint", 0);
    const String hint_string = info.get("hint_string", "");
    switch (type) {
    case Variant::NIL:
        return "Variant";
    case Variant::INT:
        if ((usage & PROPERTY_USAGE_CLASS_IS_ENUM) && !class_name.is_empty() && !class_name.begins_with("res://"))
            return to_std(class_name);
        return "int";
    case Variant::ARRAY:
        if (hint == PROPERTY_HINT_ARRAY_TYPE && !hint_string.is_empty() && !hint_string.begins_with("res://"))
            return "[" + to_std(hint_string) + "]";
        return "Array";
    case Variant::OBJECT:
        return class_name.is_empty() ? "Object" : to_std(class_name);
    default:
        return to_std(Variant::get_type_name(type));
    }
}

/// XMethodInfo.getArguments: "(name: Type, ...)".
std::string argument_text(const Array &args) {
    std::string out = "(";
    for (int64_t i = 0; i < args.size(); ++i) {
        const Dictionary arg = args[i];
        if (i > 0)
            out += ", ";
        const std::string name = to_std(String(arg.get("name", "")));
        out += name.empty() ? "arg" + std::to_string(i) : name;
        out += ": " + user_visible_type(arg);
    }
    return out + ")";
}

struct SignalEntry {
    std::string declaring_class;
    std::string name;
    Array args;
};

/// availableSignalsDetailed: the signals of the attached script chain, then
/// of the engine classes. The first declaration of a name wins.
std::vector<SignalEntry> available_signals(Node *node) {
    std::vector<SignalEntry> out;
    std::set<std::string> seen;
    auto add = [&](const std::string &declaring_class, const TypedArray<Dictionary> &signals) {
        for (int64_t i = 0; i < signals.size(); ++i) {
            const Dictionary d = signals[i];
            const std::string name = to_std(String(d.get("name", "")));
            if (name.empty() || !seen.insert(name).second)
                continue;
            out.push_back({declaring_class, name, d.get("args", Array())});
        }
    };
    Ref<Script> script = node->get_script();
    while (script.is_valid()) {
        std::string declaring = to_std(String(script->get_global_name()));
        if (declaring.empty())
            declaring = script->get_path().is_empty() ? "Attached Script" : to_std(script->get_path());
        add(declaring, script->get_script_signal_list());
        script = script->get_base_script();
    }
    for (String native = node->get_class(); !native.is_empty(); native = ClassDB::get_parent_class(native))
        add(to_std(native), ClassDB::class_get_signal_list(native, true));
    return out;
}

const SignalEntry *find_signal(const std::vector<SignalEntry> &signals, const std::string &name) {
    for (const auto &s : signals) {
        if (s.name == name)
            return &s;
    }
    return nullptr;
}

/// The connections of a signal that the scene saves (CONNECT_PERSIST).
std::vector<Dictionary> persistent_connections(Node *source, const StringName &signal) {
    std::vector<Dictionary> out;
    const TypedArray<Dictionary> list = source->get_signal_connection_list(signal);
    for (int64_t i = 0; i < list.size(); ++i) {
        const Dictionary c = list[i];
        if (int64_t(c.get("flags", 0)) & Object::CONNECT_PERSIST)
            out.push_back(c);
    }
    return out;
}

bool connection_matches(const Dictionary &connection, Node *target, const StringName &method) {
    const Callable callable = connection.get("callable", Callable());
    Object *object = callable.get_object();
    return object != nullptr && object->get_instance_id() == target->get_instance_id() &&
           callable.get_method() == method;
}

/// SignalConnectionService.hasConnectableMethod: the node (or its script) has the method.
bool has_connectable_method(Node *target, const std::string &method) {
    const StringName name = to_godot(method);
    if (target->has_method(name))
        return true;
    for (Ref<Script> script = target->get_script(); script.is_valid(); script = script->get_base_script()) {
        const TypedArray<Dictionary> methods = script->get_script_method_list();
        for (int64_t i = 0; i < methods.size(); ++i) {
            if (StringName(Dictionary(methods[i]).get("name", "")) == name)
                return true;
        }
    }
    return false;
}

/// Refreshes the Node dock and the scene tree after the do and after the undo.
void add_dock_refresh(UndoAction &action) {
    Control *base = EditorInterface::get_singleton()->get_base_control();
    if (base == nullptr)
        return;
    for (const char *cls : {"ConnectionsDock", "SceneTreeEditor"}) {
        TypedArray<Node> found = base->find_children("*", cls, true, false);
        Node *node = found.is_empty() ? nullptr : Object::cast_to<Node>(found[0]);
        if (has_method(node, "update_tree")) {
            action->add_do_method(node, "update_tree");
            action->add_undo_method(node, "update_tree");
        }
    }
}

// ---------------------------------------------------------------------------
// Handlers

proto::SignalListResult list_signals(const proto::SignalListRequest &req) {
    Node *root = edited_scene_root();
    const std::string path = normalized_path(req.path);
    Node *node = resolve_node(path, root);
    if (node == nullptr)
        fail("Could not resolve node path: " + path);
    proto::SignalListResult r;
    r.node_path = path;
    for (const auto &s : available_signals(node)) {
        proto::SignalInfo info;
        info.name = s.name;
        info.class_name = s.declaring_class;
        info.arguments = argument_text(s.args);
        info.argument_count = s.args.size();
        info.connection_count = int64_t(persistent_connections(node, to_godot(s.name)).size());
        r.signals.push_back(info);
    }
    std::stable_sort(r.signals.begin(), r.signals.end(), [](const auto &a, const auto &b) {
        return to_godot(a.name).nocasecmp_to(to_godot(b.name)) < 0;
    });
    return r;
}

proto::SignalConnectionResult connect_signal(const proto::SignalConnectionRequest &req) {
    Node *root = edited_scene_root();
    const std::string signal_name = trim(req.signal_name);
    const std::string method_name = trim(req.method_name);
    const std::string source_path = normalized_path(req.source_path);
    const std::string target_path = normalized_path(req.target_path);
    if (signal_name.empty())
        fail("Signal name may not be empty");
    if (method_name.empty())
        fail("Method name may not be empty");
    if (!to_godot(method_name).is_valid_ascii_identifier())
        fail("Method name must be a valid identifier");
    Node *source = resolve_node(source_path, root);
    if (source == nullptr)
        fail("Could not resolve source node path: " + source_path);
    Node *target = resolve_node(target_path, root);
    if (target == nullptr)
        fail("Could not resolve target node path: " + target_path);
    const auto signals = available_signals(source);
    const SignalEntry *signal = find_signal(signals, signal_name);
    if (signal == nullptr)
        fail("Unknown signal '" + signal_name + "' on " + source_path);
    if (!has_connectable_method(target, method_name))
        fail("Target method not found: " + method_name);

    const StringName signal_sn = to_godot(signal_name);
    const StringName method_sn = to_godot(method_name);
    for (const auto &c : persistent_connections(source, signal_sn)) {
        if (connection_matches(c, target, method_sn))
            fail("Signal connection already exists");
    }
    const Callable callable(target, method_sn);
    UndoAction action("Connect " + signal->name + " to " + method_name, root);
    action->add_do_method(source, "connect", signal_sn, callable, int64_t(Object::CONNECT_PERSIST));
    action->add_undo_method(source, "disconnect", signal_sn, callable);
    add_dock_refresh(action);
    action.commit();
    EditorInterface::get_singleton()->mark_scene_as_unsaved();

    proto::SignalConnectionResult r;
    r.signal_name = signal_name;
    r.source_path = source_path;
    r.target_path = target_path;
    r.method_name = method_name;
    return r;
}

proto::SignalConnectionResult disconnect_signal(const proto::SignalConnectionRequest &req) {
    Node *root = edited_scene_root();
    const std::string signal_name = trim(req.signal_name);
    const std::string method_name = trim(req.method_name);
    const std::string source_path = normalized_path(req.source_path);
    const std::string target_path = normalized_path(req.target_path);
    if (signal_name.empty())
        fail("Signal name may not be empty");
    if (method_name.empty())
        fail("Method name may not be empty");
    Node *source = resolve_node(source_path, root);
    if (source == nullptr)
        fail("Could not resolve source node path: " + source_path);
    Node *target = resolve_node(target_path, root);
    if (target == nullptr)
        fail("Could not resolve target node path: " + target_path);
    if (find_signal(available_signals(source), signal_name) == nullptr)
        fail("Unknown signal '" + signal_name + "' on " + source_path);

    const StringName signal_sn = to_godot(signal_name);
    const StringName method_sn = to_godot(method_name);
    std::optional<Dictionary> connection;
    for (const auto &c : persistent_connections(source, signal_sn)) {
        if (connection_matches(c, target, method_sn)) {
            connection = c;
            break;
        }
    }
    if (!connection)
        fail("Signal connection not found");
    const Callable callable = connection->get("callable", Callable());
    const int64_t flags = connection->get("flags", 0);
    UndoAction action("Disconnect method", root);
    action->add_do_method(source, "disconnect", signal_sn, callable);
    action->add_undo_method(source, "connect", signal_sn, callable, flags);
    add_dock_refresh(action);
    action.commit();
    EditorInterface::get_singleton()->mark_scene_as_unsaved();

    proto::SignalConnectionResult r;
    r.signal_name = signal_name;
    r.source_path = source_path;
    r.target_path = target_path;
    r.method_name = method_name;
    return r;
}

} // namespace

void register_signal_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::signalList>(list_signals);
    d.on<proto::method::signalConnect>(connect_signal);
    d.on<proto::method::signalDisconnect>(disconnect_signal);
}

} // namespace xo
