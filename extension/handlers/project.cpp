// project requests: setting, autoload, shader-global, types and class (port of
// getProjectSetting ... listProjectTypes in Xogot/Mac/XogotRemoteControl.swift
// and of Xogot/Mac/XogotRemoteControl+ClassDB.swift).
//
// Xogot gets the autoload and shader-global panels from the fork (EditorXogot).
// Here the panels are found in the editor tree by class name. When a panel is
// not found, the change is still correct, but the panel shows it later.
//
// The shader globals come from the project settings (shader_globals/<name>),
// not from the RenderingServer: a headless editor has a dummy RenderingServer
// that keeps no globals. The RenderingServer still gets each change.
//
// Class documentation comes from the editor documentation cache
// (editor_doc_cache-<major>.<minor>.res in the editor cache folder). Stock
// Godot has no API for the documentation.
#include <algorithm>
#include <map>
#include <set>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_paths.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

ProjectSettings *settings() { return ProjectSettings::get_singleton(); }

/// Variant.description in the Swift server: the text of String(value).
std::string value_description(const Variant &v) { return to_std(String(v)); }

/// GameAutomation.variantString: var_to_str, cut to `limit` characters.
std::string variant_string(const Variant &v, int64_t limit) {
    String text = UtilityFunctions::var_to_str(v);
    if (text.length() > limit)
        text = text.substr(0, limit) + String::utf8("…");
    return to_std(text);
}

bool starts_with(const std::string &s, const std::string &prefix) { return s.rfind(prefix, 0) == 0; }

/// The first node of a class in the editor tree, or nullptr. The editor
/// panels (ProjectSettingsEditor, EditorAutoloadSettings, ...) are not in the
/// extension API, but their bound methods can be called by name.
Node *find_editor_node(const char *class_name) {
    Control *base = EditorInterface::get_singleton()->get_base_control();
    if (base == nullptr)
        return nullptr;
    TypedArray<Node> found = base->find_children("*", class_name, true, false);
    return found.is_empty() ? nullptr : Object::cast_to<Node>(found[0]);
}

/// Adds a call to a method of an editor panel to both lists of an action,
/// when the panel and the method exist.
void add_panel_call(UndoAction &action, Node *panel, const char *method, const Variant &arg = Variant()) {
    if (!has_method(panel, method))
        return;
    if (arg.get_type() == Variant::NIL) {
        action->add_do_method(panel, method);
        action->add_undo_method(panel, method);
    } else {
        action->add_do_method(panel, method, arg);
        action->add_undo_method(panel, method, arg);
    }
}

/// Saves project.godot after the do and after the undo, so an undo is saved too.
void add_save(UndoAction &action) {
    action->add_do_method(settings(), "save");
    action->add_undo_method(settings(), "save");
}

void save_project_settings() {
    const Error error = settings()->save();
    if (error != OK)
        fail("Could not save project settings: " + std::to_string(int(error)));
}

std::vector<std::string> setting_names_with_prefix(const std::string &prefix) {
    std::vector<std::string> out;
    const TypedArray<Dictionary> list = settings()->get_property_list();
    for (int64_t i = 0; i < list.size(); ++i) {
        const std::string name = to_std(String(Dictionary(list[i])["name"]));
        if (starts_with(name, prefix) && name.size() > prefix.size())
            out.push_back(name.substr(prefix.size()));
    }
    return out;
}

/// localizedStandardCompare: case-insensitive, numbers by value.
bool natural_less(const std::string &a, const std::string &b) {
    return to_godot(a).naturalnocasecmp_to(to_godot(b)) < 0;
}

bool nocase_less(const std::string &a, const std::string &b) { return to_godot(a).nocasecmp_to(to_godot(b)) < 0; }

// ---------------------------------------------------------------------------
// setting

std::string validated_setting_key(const std::string &key) {
    const std::string t = trim(key);
    if (t.empty())
        fail("Project setting key may not be empty");
    return t;
}

/// The value of a setting, or NIL when there is no such setting.
Variant setting_value(const std::string &key) {
    if (!settings()->has_setting(to_godot(key)))
        return Variant();
    return settings()->get_setting_with_override(StringName(to_godot(key)));
}

proto::ProjectSettingResult get_setting(const proto::ProjectSettingGetRequest &req) {
    const std::string key = validated_setting_key(req.key);
    const Variant value = setting_value(key);
    if (value.get_type() == Variant::NIL)
        fail("Project setting not found: " + key);
    return {key, value_description(value)};
}

proto::ProjectSettingResult set_setting(const proto::ProjectSettingSetRequest &req) {
    const std::string key = validated_setting_key(req.key);
    const std::string raw = trim(req.value);
    if (raw.empty())
        fail("Project setting value may not be empty");
    const String text = to_godot(raw);
    Variant value;
    if (raw[0] == '#' && Color::html_is_valid(text))
        value = Color::html(text);
    else
        value = UtilityFunctions::str_to_var(text);
    // A null value erases the setting in Godot, so it is not a value to set.
    if (value.get_type() == Variant::NIL)
        fail(raw == "null" ? "Project setting value may not be null"
                           : "Could not parse project setting value '" + req.value + "'");
    settings()->set_setting(to_godot(key), value);
    save_project_settings();
    const Variant stored = setting_value(key);
    if (stored.get_type() == Variant::NIL)
        fail("Project setting was not stored: " + key);
    return {key, value_description(stored)};
}

// ---------------------------------------------------------------------------
// autoload

/// Reserved words of GDScript. An autoload with one of these names cannot be used.
const std::set<std::string> kReservedWords = {
    "and",      "as",     "assert",   "await",  "break",  "breakpoint", "class",     "class_name", "const",
    "continue", "elif",   "else",     "enum",   "extends", "false",     "for",       "func",       "if",
    "in",       "is",     "match",    "namespace", "not", "null",       "or",        "pass",       "preload",
    "return",   "self",   "signal",   "static", "super",  "trait",      "true",      "var",        "void",
    "when",     "while",  "yield",    "INF",    "NAN",    "PI",         "TAU"};

bool is_global_script_class(const String &name) {
    const TypedArray<Dictionary> classes = settings()->get_global_class_list();
    for (int64_t i = 0; i < classes.size(); ++i) {
        if (String(Dictionary(classes[i])["class"]) == name)
            return true;
    }
    return false;
}

/// EditorAutoloadSettings::_autoload_name_is_valid. The global constant check
/// is not done: the extension API has no list of global constants.
std::string autoload_name_error(const std::string &name) {
    const String n = to_godot(name);
    if (!n.is_valid_unicode_identifier())
        return "Must be a valid Unicode identifier.";
    if (ClassDB::class_exists(n))
        return "Must not collide with an existing engine class name.";
    if (is_global_script_class(n))
        return "Must not collide with an existing global script class name.";
    for (int t = 0; t < Variant::VARIANT_MAX; ++t) {
        if (Variant::get_type_name(Variant::Type(t)) == n)
            return "Must not collide with an existing built-in type name.";
    }
    if (kReservedWords.count(name))
        return "Keyword cannot be used as an Autoload name.";
    return "";
}

std::string validated_autoload_name(const std::string &name, bool require_available_name = true) {
    const std::string t = trim(name);
    if (t.empty())
        fail("Autoload name may not be empty");
    if (t.find('/') != std::string::npos)
        fail("Autoload name may not contain '/'");
    if (require_available_name) {
        const std::string error = autoload_name_error(t);
        if (!error.empty())
            fail(error);
    }
    return t;
}

std::vector<proto::ProjectAutoloadEntry> autoload_entries() {
    std::vector<proto::ProjectAutoloadEntry> out;
    for (const std::string &name : setting_names_with_prefix("autoload/")) {
        const Variant raw = setting_value("autoload/" + name);
        if (raw.get_type() != Variant::STRING && raw.get_type() != Variant::STRING_NAME)
            continue;
        std::string path = to_std(String(raw));
        const bool global = starts_with(path, "*");
        if (global)
            path.erase(0, 1);
        out.push_back({name, path, global});
    }
    std::stable_sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return natural_less(a.name, b.name); });
    return out;
}

Node *autoload_panel() { return find_editor_node("EditorAutoloadSettings"); }

void add_autoload_panel_calls(UndoAction &action) {
    Node *panel = autoload_panel();
    add_panel_call(action, panel, "update_autoload");
    if (panel != nullptr) {
        action->add_do_method(panel, "emit_signal", "autoload_changed");
        action->add_undo_method(panel, "emit_signal", "autoload_changed");
    }
}

proto::ProjectAutoloadMutationResult add_autoload(const proto::ProjectAutoloadAddRequest &req) {
    const std::string name = validated_autoload_name(req.name);
    const std::string path = res_path(req.path);
    if (!FileAccess::file_exists(to_godot(path)))
        fail("Autoload script does not exist: " + path);
    const std::string key = "autoload/" + name;
    if (settings()->has_setting(to_godot(key)))
        fail("Autoload already exists: " + name);

    const String stored = to_godot((req.global ? "*" : "") + path);
    UndoAction action("Add Autoload", settings());
    action->add_do_property(settings(), to_godot(key), stored);
    action->add_undo_property(settings(), to_godot(key), Variant());
    add_autoload_panel_calls(action);
    add_save(action);
    action.commit();
    save_project_settings();
    return {name, path, req.global};
}

proto::ProjectAutoloadMutationResult remove_autoload(const proto::ProjectAutoloadRemoveRequest &req) {
    const std::string name = validated_autoload_name(req.name, false);
    const std::string key = "autoload/" + name;
    const Variant old_value = setting_value(key);
    if (old_value.get_type() != Variant::STRING && old_value.get_type() != Variant::STRING_NAME)
        fail("Autoload does not exist: " + name);
    const int32_t order = settings()->get_order(to_godot(key));

    UndoAction action("Remove Autoload", settings());
    action->add_do_property(settings(), to_godot(key), Variant());
    action->add_undo_property(settings(), to_godot(key), old_value);
    action->add_undo_method(settings(), "set_order", to_godot(key), order);
    add_autoload_panel_calls(action);
    add_save(action);
    action.commit();
    save_project_settings();

    std::string path = to_std(String(old_value));
    const bool global = starts_with(path, "*");
    if (global)
        path.erase(0, 1);
    return {name, path, global};
}

// ---------------------------------------------------------------------------
// shader-global

/// The type names of RenderingServer.GlobalShaderParameterType. `godot` is the
/// name that Godot writes in project.godot; `swift` is the name that the Swift
/// server reports (and accepts, in lower case).
struct ShaderGlobalType {
    const char *godot;
    const char *swift;
};

const ShaderGlobalType kShaderGlobalTypes[] = {
    {"bool", "bool"},         {"bvec2", "bvec2"},           {"bvec3", "bvec3"},
    {"bvec4", "bvec4"},       {"int", "int"},               {"ivec2", "ivec2"},
    {"ivec3", "ivec3"},       {"ivec4", "ivec4"},           {"rect2i", "rect2i"},
    {"uint", "uint"},         {"uvec2", "uvec2"},           {"uvec3", "uvec3"},
    {"uvec4", "uvec4"},       {"float", "float"},           {"vec2", "vec2"},
    {"vec3", "vec3"},         {"vec4", "vec4"},             {"color", "color"},
    {"rect2", "rect2"},       {"mat2", "mat2"},             {"mat3", "mat3"},
    {"mat4", "mat4"},         {"transform_2d", "transform_2d"}, {"transform", "transform_3d"},
    {"sampler2D", "sampler2d"}, {"sampler2DArray", "sampler2DArray"}, {"sampler3D", "sampler3d"},
    {"samplerCube", "samplerCube"}, {"samplerExternalOES", "samplerExternalOES"},
};
constexpr int kShaderGlobalTypeCount = int(sizeof(kShaderGlobalTypes) / sizeof(kShaderGlobalTypes[0]));

/// shaderGlobalVariantType: the index of a type name that the user typed.
int shader_global_type_index(const std::string &raw) {
    const std::string t = to_std(to_godot(trim(raw)).to_lower());
    static const std::map<std::string, int> aliases = {
        {"double", 13},        {"transform2d", 22},        {"transform3d", 23},       {"transform_3d", 23},
        {"transform", 23},     {"samplerext", 28},         {"samplerexternaloes", 28}};
    if (auto it = aliases.find(t); it != aliases.end())
        return it->second;
    for (int i = 0; i < kShaderGlobalTypeCount; ++i) {
        if (to_std(String(kShaderGlobalTypes[i].godot).to_lower()) == t ||
            to_std(String(kShaderGlobalTypes[i].swift).to_lower()) == t)
            return i;
    }
    fail("Unknown shader global type: " + raw);
}

/// The index of a type name in project.godot, or -1.
int shader_global_setting_type_index(const String &name) {
    for (int i = 0; i < kShaderGlobalTypeCount; ++i) {
        if (name == kShaderGlobalTypes[i].godot || name == kShaderGlobalTypes[i].swift)
            return i;
    }
    return -1;
}

std::string validated_shader_global_name(const std::string &name) {
    const std::string t = trim(name);
    if (t.empty())
        fail("Shader global name may not be empty");
    if (t.find('/') != std::string::npos)
        fail("Shader global name may not contain '/'");
    return t;
}

std::string shader_global_key(const std::string &name) { return "shader_globals/" + name; }

bool shader_global_exists(const std::string &name) {
    return setting_value(shader_global_key(name)).get_type() == Variant::DICTIONARY;
}

proto::ProjectShaderGlobalEntry shader_global_entry(const std::string &name) {
    const Variant raw = setting_value(shader_global_key(name));
    if (raw.get_type() != Variant::DICTIONARY)
        fail("Shader global does not exist: " + name);
    const Dictionary d = raw;
    const String type = d.get("type", "");
    const int index = shader_global_setting_type_index(type);
    return {name, index < 0 ? to_std(type) : kShaderGlobalTypes[index].swift, value_description(d.get("value", Variant()))};
}

Dictionary shader_global_setting(int type_index, const Variant &value) {
    Dictionary d;
    d["type"] = kShaderGlobalTypes[type_index].godot;
    d["value"] = value;
    return d;
}

void add_shader_globals_panel_call(UndoAction &action) {
    add_panel_call(action, find_editor_node("ShaderGlobalsEditor"), "_changed");
}

RenderingServer *rs() { return RenderingServer::get_singleton(); }

proto::ProjectShaderGlobalEntry add_shader_global(const proto::ProjectShaderGlobalAddRequest &req) {
    const std::string name = validated_shader_global_name(req.name);
    if (shader_global_exists(name))
        fail("Shader global already exists: " + name);
    const int type = shader_global_type_index(req.type);
    const Variant value = parse_variant(req.value, "value");
    const String key = to_godot(shader_global_key(name));

    UndoAction action("Add Shader Global", settings());
    action->add_do_method(rs(), "global_shader_parameter_add", to_godot(name), type, value);
    action->add_undo_method(rs(), "global_shader_parameter_remove", to_godot(name));
    action->add_do_property(settings(), key, shader_global_setting(type, value));
    action->add_undo_property(settings(), key, Variant());
    add_shader_globals_panel_call(action);
    add_save(action);
    action.commit();
    save_project_settings();
    return shader_global_entry(name);
}

proto::ProjectShaderGlobalEntry set_shader_global(const proto::ProjectShaderGlobalSetRequest &req) {
    const std::string name = validated_shader_global_name(req.name);
    if (!shader_global_exists(name))
        fail("Shader global does not exist: " + name);
    const Variant value = parse_variant(req.value, "value");
    const String key = to_godot(shader_global_key(name));
    const Dictionary previous = setting_value(shader_global_key(name));
    int type = shader_global_setting_type_index(previous.get("type", ""));
    if (type < 0)
        type = 13;
    const Variant previous_value = previous.get("value", Variant());

    UndoAction action("Set Shader Global", settings());
    action->add_do_method(rs(), "global_shader_parameter_set", to_godot(name), value);
    action->add_undo_method(rs(), "global_shader_parameter_set", to_godot(name), previous_value);
    action->add_do_property(settings(), key, shader_global_setting(type, value));
    action->add_undo_property(settings(), key, previous.duplicate());
    add_shader_globals_panel_call(action);
    add_save(action);
    action.commit();
    save_project_settings();
    return shader_global_entry(name);
}

proto::ProjectShaderGlobalEntry remove_shader_global(const proto::ProjectShaderGlobalRemoveRequest &req) {
    const std::string name = validated_shader_global_name(req.name);
    proto::ProjectShaderGlobalEntry entry = shader_global_entry(name);
    const String key = to_godot(shader_global_key(name));
    const Dictionary previous = setting_value(shader_global_key(name));
    int type = shader_global_setting_type_index(previous.get("type", ""));
    if (type < 0)
        type = 13;

    UndoAction action("Remove Shader Global", settings());
    action->add_do_method(rs(), "global_shader_parameter_remove", to_godot(name));
    action->add_undo_method(rs(), "global_shader_parameter_add", to_godot(name), type, previous.get("value", Variant()));
    action->add_do_property(settings(), key, Variant());
    action->add_undo_property(settings(), key, previous.duplicate());
    add_shader_globals_panel_call(action);
    add_save(action);
    action.commit();
    save_project_settings();
    return entry;
}

// ---------------------------------------------------------------------------
// Documentation (the editor documentation cache)

/// The class documentation dictionaries (DocData::ClassDoc::to_dict), by class
/// name. Empty when the cache is not there.
const std::map<std::string, Dictionary> &doc_classes() {
    static std::map<std::string, Dictionary> classes;
    static bool loaded = false;
    if (loaded)
        return classes;
    loaded = true;
    EditorPaths *paths = EditorInterface::get_singleton()->get_editor_paths();
    if (paths == nullptr)
        return classes;
    const Dictionary version = Engine::get_singleton()->get_version_info();
    const String file = paths->get_cache_dir().path_join(
        vformat("editor_doc_cache-%d.%d.res", int64_t(version["major"]), int64_t(version["minor"])));
    if (!FileAccess::file_exists(file))
        return classes;
    Ref<Resource> cache = ResourceLoader::get_singleton()->load(file, "", ResourceLoader::CACHE_MODE_IGNORE);
    if (cache.is_null() || !cache->has_meta("classes"))
        return classes;
    const Array list = cache->get_meta("classes");
    for (int64_t i = 0; i < list.size(); ++i) {
        const Dictionary d = list[i];
        classes[to_std(String(d.get("name", "")))] = d;
    }
    return classes;
}

/// ClassDocs in XogotRemoteControl+ClassDB.swift.
struct ClassDocs {
    std::optional<std::string> brief;
    std::optional<std::string> description;
    std::map<std::string, std::string> members;

    ClassDocs() = default;
    explicit ClassDocs(const std::string &class_name) {
        const auto &classes = doc_classes();
        auto it = classes.find(class_name);
        if (it == classes.end())
            return;
        const Dictionary &d = it->second;
        if (d.has("brief_description"))
            brief = to_std(String(d["brief_description"]).strip_edges());
        if (d.has("description"))
            description = to_std(String(d["description"]).strip_edges());
        for (const char *section : {"methods", "properties", "signals", "constants"}) {
            const Array list = d.get(section, Array());
            for (int64_t i = 0; i < list.size(); ++i) {
                const Dictionary entry = list[i];
                const std::string text = to_std(String(entry.get("description", "")).strip_edges());
                if (!text.empty())
                    members[std::string(section) + "/" + to_std(String(entry.get("name", "")))] = text;
            }
        }
    }

    std::optional<std::string> text(const char *section, const std::string &name) const {
        auto it = members.find(std::string(section) + "/" + name);
        if (it == members.end())
            return std::nullopt;
        return it->second;
    }
};

/// getBriefDocumentation: the brief description of a class, or "".
std::string brief_documentation(const std::string &class_name) {
    const auto &classes = doc_classes();
    auto it = classes.find(class_name);
    if (it == classes.end())
        return "";
    return to_std(String(it->second.get("brief_description", "")).strip_edges());
}

// ---------------------------------------------------------------------------
// types

struct ScriptClass {
    std::string name;
    std::string base;
    std::string path;
    bool is_abstract = false;
};

std::map<std::string, ScriptClass> script_classes() {
    std::map<std::string, ScriptClass> out;
    const TypedArray<Dictionary> classes = settings()->get_global_class_list();
    for (int64_t i = 0; i < classes.size(); ++i) {
        const Dictionary d = classes[i];
        ScriptClass c;
        c.name = to_std(String(d.get("class", "")));
        c.base = to_std(String(d.get("base", "")));
        c.path = to_std(String(d.get("path", "")));
        c.is_abstract = bool(d.get("is_abstract", false));
        if (!c.name.empty())
            out[c.name] = c;
    }
    return out;
}

/// The engine class that a script class extends at the end of its chain.
std::string script_native_base(const std::string &name, const std::map<std::string, ScriptClass> &scripts) {
    std::string current = name;
    std::set<std::string> seen;
    while (seen.insert(current).second) {
        auto it = scripts.find(current);
        if (it == scripts.end())
            return current;
        current = it->second.base;
    }
    return current;
}

bool native_exists(const std::string &name) { return ClassDB::class_exists(StringName(to_godot(name))); }

bool type_inherits(const std::string &type, const std::string &base, const std::map<std::string, ScriptClass> &scripts) {
    std::string current = type;
    std::set<std::string> seen;
    while (seen.insert(current).second) {
        if (current == base)
            return true;
        if (native_exists(current))
            return native_exists(base) && ClassDB::is_parent_class(to_godot(current), to_godot(base));
        auto it = scripts.find(current);
        if (it == scripts.end())
            return false;
        current = it->second.base;
    }
    return false;
}

bool native_can_instantiate(const std::string &name) {
    return name != "AnimationMixer" && ClassDB::can_instantiate(StringName(to_godot(name)));
}

std::optional<proto::ProjectTypeInfo> type_info(const std::string &name, bool include_docs,
                                                const std::map<std::string, ScriptClass> &scripts) {
    proto::ProjectTypeInfo info;
    info.type = name;
    if (native_exists(name)) {
        info.parent_class = to_std(String(ClassDB::get_parent_class(to_godot(name))));
        info.kind = "native";
        info.can_instantiate = native_can_instantiate(name);
        info.is_abstract = !info.can_instantiate;
    } else if (auto it = scripts.find(name); it != scripts.end()) {
        info.parent_class = script_native_base(name, scripts);
        info.kind = "script";
        info.is_abstract = it->second.is_abstract;
        info.can_instantiate = !info.is_abstract;
        info.path = it->second.path;
    } else {
        return std::nullopt;
    }
    if (include_docs)
        info.docs = brief_documentation(name);
    return info;
}

proto::ProjectTypesResult list_types(const proto::ProjectTypesRequest &req) {
    const auto scripts = script_classes();
    std::optional<std::string> base;
    if (req.base_node && !trim(*req.base_node).empty())
        base = trim(*req.base_node);
    if (base && !native_exists(*base) && !scripts.count(*base))
        fail("Unknown base type: " + *base);

    std::set<std::string> seen;
    proto::ProjectTypesResult result;
    auto add = [&](const std::string &raw) {
        const std::string name = trim(raw);
        if (name.empty() || !seen.insert(name).second)
            return;
        if (base && !type_inherits(name, *base, scripts))
            return;
        if (auto info = type_info(name, req.include_docs, scripts))
            result.types.push_back(*info);
    };
    const PackedStringArray natives = ClassDB::get_class_list();
    for (int64_t i = 0; i < natives.size(); ++i)
        add(to_std(natives[i]));
    for (const auto &entry : scripts)
        add(entry.first);
    std::stable_sort(result.types.begin(), result.types.end(),
                     [](const auto &a, const auto &b) { return nocase_less(a.type, b.type); });
    return result;
}

// ---------------------------------------------------------------------------
// class

/// classTypeName: the type name of a property, argument or return value.
std::string class_type_name(const Dictionary &d) {
    const auto type = static_cast<Variant::Type>(int64_t(d.get("type", 0)));
    const std::string class_name = to_std(String(d.get("class_name", "")));
    switch (type) {
    case Variant::NIL:
        return "Variant";
    case Variant::OBJECT:
        return class_name.empty() ? "Object" : class_name;
    case Variant::INT:
        return class_name.empty() ? "int" : class_name;
    default:
        return to_std(Variant::get_type_name(type));
    }
}

/// The return type of a method. A NIL return is "void", unless its usage has
/// PROPERTY_USAGE_NIL_IS_VARIANT (Swift says "Variant" for both).
std::string return_type_name(const Dictionary &method) {
    if (!method.has("return"))
        return "void";
    const Dictionary ret = method["return"];
    if (int64_t(ret.get("type", 0)) == Variant::NIL && !(int64_t(ret.get("usage", 0)) & PROPERTY_USAGE_NIL_IS_VARIANT))
        return "void";
    return class_type_name(ret);
}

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

std::vector<proto::ClassArgument> class_arguments(const Dictionary &d) {
    const Array defaults = d.get("default_args", Array());
    const Array args = d.get("args", Array());
    std::vector<proto::ClassArgument> out;
    const int64_t count = args.size();
    for (int64_t i = 0; i < count; ++i) {
        const Dictionary entry = args[i];
        proto::ClassArgument arg;
        arg.name = to_std(String(entry.get("name", "")));
        arg.type = class_type_name(entry);
        // Defaults apply to the trailing arguments.
        const int64_t default_index = i - (count - defaults.size());
        if (default_index >= 0 && default_index < defaults.size())
            arg.default_value = variant_string(defaults[default_index], 128);
        out.push_back(arg);
    }
    return out;
}

struct NativeMembers {
    std::vector<proto::ClassProperty> properties;
    std::vector<proto::ClassMethod> methods;
    std::vector<proto::ClassSignal> signals;
    std::vector<proto::ClassEnum> enums;
    std::vector<proto::ClassConstant> constants;
    std::vector<std::string> ancestors;
};

NativeMembers native_members(const std::string &class_name, bool include_inherited, const ClassDocs &docs) {
    std::vector<std::string> chain;
    for (std::string current = class_name; !current.empty();
         current = to_std(String(ClassDB::get_parent_class(to_godot(current)))))
        chain.push_back(current);
    NativeMembers m;
    m.ancestors.assign(chain.begin() + 1, chain.end());
    const std::vector<std::string> owners = include_inherited ? chain : std::vector<std::string>{class_name};
    const StringName class_sn = to_godot(class_name);
    for (const std::string &owner : owners) {
        const StringName name = to_godot(owner);
        const TypedArray<Dictionary> props = ClassDB::class_get_property_list(name, true);
        for (int64_t i = 0; i < props.size(); ++i) {
            const Dictionary info = props[i];
            const int64_t usage = info.get("usage", 0);
            if (usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP))
                continue;
            proto::ClassProperty p;
            p.name = to_std(String(info.get("name", "")));
            p.type = user_visible_type(info);
            const Variant def = ClassDB::class_get_property_default_value(class_sn, StringName(to_godot(p.name)));
            if (def.get_type() != Variant::NIL)
                p.default_value = variant_string(def, 256);
            p.declared_in = owner;
            p.description = docs.text("properties", p.name);
            m.properties.push_back(p);
        }
        const TypedArray<Dictionary> methods = ClassDB::class_get_method_list(name, true);
        for (int64_t i = 0; i < methods.size(); ++i) {
            const Dictionary d = methods[i];
            proto::ClassMethod method;
            method.name = to_std(String(d.get("name", "")));
            if (method.name.empty())
                continue;
            const int64_t flags = d.get("flags", 0);
            if (flags & 4)
                method.qualifiers.push_back("const");
            if (flags & 8)
                method.qualifiers.push_back("virtual");
            if (flags & 16)
                method.qualifiers.push_back("vararg");
            if (flags & 32)
                method.qualifiers.push_back("static");
            method.args = class_arguments(d);
            method.return_type = return_type_name(d);
            method.declared_in = owner;
            method.description = docs.text("methods", method.name);
            m.methods.push_back(method);
        }
        const TypedArray<Dictionary> signals = ClassDB::class_get_signal_list(name, true);
        for (int64_t i = 0; i < signals.size(); ++i) {
            const Dictionary d = signals[i];
            proto::ClassSignal s;
            s.name = to_std(String(d.get("name", "")));
            if (s.name.empty())
                continue;
            s.args = class_arguments(d);
            s.declared_in = owner;
            s.description = docs.text("signals", s.name);
            m.signals.push_back(s);
        }
        std::set<std::string> enum_members;
        const PackedStringArray enum_names = ClassDB::class_get_enum_list(name, true);
        for (int64_t i = 0; i < enum_names.size(); ++i) {
            proto::ClassEnum e;
            e.name = to_std(enum_names[i]);
            e.declared_in = owner;
            const PackedStringArray values = ClassDB::class_get_enum_constants(name, enum_names[i], true);
            for (int64_t v = 0; v < values.size(); ++v) {
                const std::string value_name = to_std(values[v]);
                enum_members.insert(value_name);
                e.values.push_back({value_name, std::to_string(ClassDB::class_get_integer_constant(name, values[v])),
                                    docs.text("constants", value_name)});
            }
            m.enums.push_back(e);
        }
        const PackedStringArray constants = ClassDB::class_get_integer_constant_list(name, true);
        for (int64_t i = 0; i < constants.size(); ++i) {
            const std::string constant = to_std(constants[i]);
            if (enum_members.count(constant))
                continue;
            m.constants.push_back({constant, std::to_string(ClassDB::class_get_integer_constant(name, constants[i])),
                                   docs.text("constants", constant)});
        }
    }
    return m;
}

/// Runs scriptOutline in the process (the same request as `xo script outline`).
json script_outline(XoEditorPlugin &plugin, const std::string &path) {
    json reply;
    plugin.dispatcher().dispatch_local("scriptOutline", json{{"path", path}}, [&](const json &r) { reply = r; });
    if (reply.contains("error"))
        fail(reply["error"].value("message", "Could not outline " + path));
    return reply.value("result", json::object());
}

std::vector<proto::ClassArgument> outline_args(const json &args) {
    std::vector<proto::ClassArgument> out;
    for (const auto &a : args)
        out.push_back({a.value("name", ""), a.value("type", ""), std::nullopt});
    return out;
}

proto::ClassInfoResult class_info(XoEditorPlugin &plugin, const proto::ClassInfoRequest &req) {
    const std::string name = trim(req.name);
    if (name.empty())
        fail("Class name may not be empty");
    const ClassDocs docs = req.include_docs ? ClassDocs(name) : ClassDocs();
    proto::ClassInfoResult r;
    r.name = name;
    r.brief_description = docs.brief;
    r.description = docs.description;

    if (native_exists(name)) {
        NativeMembers m = native_members(name, req.include_inherited, docs);
        r.kind = "native";
        r.parent_class = to_std(String(ClassDB::get_parent_class(to_godot(name))));
        r.ancestors = m.ancestors;
        r.can_instantiate = native_can_instantiate(name);
        r.is_abstract = !r.can_instantiate;
        r.properties = std::move(m.properties);
        r.methods = std::move(m.methods);
        r.signals = std::move(m.signals);
        r.enums = std::move(m.enums);
        r.constants = std::move(m.constants);
        const PackedStringArray inheritors = ClassDB::get_inheriters_from_class(to_godot(name));
        for (int64_t i = 0; i < inheritors.size(); ++i)
            r.inheritors.push_back(to_std(inheritors[i]));
        std::sort(r.inheritors.begin(), r.inheritors.end());
        return r;
    }

    const auto scripts = script_classes();
    auto it = scripts.find(name);
    if (it == scripts.end())
        fail("Unknown class: " + name);
    const std::string native_base = script_native_base(name, scripts);
    const json outline = script_outline(plugin, it->second.path);
    for (const auto &p : outline.value("properties", json::array()))
        r.properties.push_back({p.value("name", ""), p.value("type", ""), std::nullopt, name, std::nullopt});
    for (const auto &m : outline.value("methods", json::array())) {
        proto::ClassMethod method;
        method.name = m.value("name", "");
        method.args = outline_args(m.value("args", json::array()));
        method.return_type = m.value("return_type", "");
        if (m.value("is_static", false))
            method.qualifiers.push_back("static");
        method.declared_in = name;
        r.methods.push_back(method);
    }
    for (const auto &s : outline.value("signals", json::array()))
        r.signals.push_back({s.value("name", ""), outline_args(s.value("args", json::array())), name, std::nullopt});
    for (const auto &c : outline.value("constants", json::array()))
        r.constants.push_back({c.value("name", ""), c.value("value", ""), std::nullopt});
    std::optional<std::string> base_script;
    if (outline.contains("base_script") && outline["base_script"].is_string())
        base_script = outline["base_script"].get<std::string>();
    if (base_script)
        r.ancestors.push_back(*base_script);
    if (req.include_inherited && native_exists(native_base)) {
        NativeMembers m = native_members(native_base, true, ClassDocs());
        r.properties.insert(r.properties.end(), m.properties.begin(), m.properties.end());
        r.methods.insert(r.methods.end(), m.methods.begin(), m.methods.end());
        r.signals.insert(r.signals.end(), m.signals.begin(), m.signals.end());
        r.enums = std::move(m.enums);
        r.ancestors.push_back(native_base);
        r.ancestors.insert(r.ancestors.end(), m.ancestors.begin(), m.ancestors.end());
    } else {
        r.ancestors.push_back(native_base);
    }
    r.kind = "script";
    r.parent_class = base_script.value_or(native_base);
    r.is_abstract = it->second.is_abstract;
    r.can_instantiate = !r.is_abstract;
    r.path = it->second.path;
    return r;
}

} // namespace

void register_project_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::projectSettingGet>(get_setting);
    d.on<proto::method::projectSettingSet>(set_setting);
    d.on<proto::method::projectAutoloadList>([](const proto::Empty &) {
        return proto::ProjectAutoloadListResult{autoload_entries()};
    });
    d.on<proto::method::projectAutoloadAdd>(add_autoload);
    d.on<proto::method::projectAutoloadRemove>(remove_autoload);
    d.on<proto::method::projectShaderGlobalList>([](const proto::Empty &) {
        proto::ProjectShaderGlobalListResult result;
        std::vector<std::string> names = setting_names_with_prefix("shader_globals/");
        std::stable_sort(names.begin(), names.end(), natural_less);
        for (const std::string &name : names) {
            if (shader_global_exists(name))
                result.globals.push_back(shader_global_entry(name));
        }
        return result;
    });
    d.on<proto::method::projectShaderGlobalGet>([](const proto::ProjectShaderGlobalGetRequest &req) {
        return shader_global_entry(validated_shader_global_name(req.name));
    });
    d.on<proto::method::projectShaderGlobalAdd>(add_shader_global);
    d.on<proto::method::projectShaderGlobalSet>(set_shader_global);
    d.on<proto::method::projectShaderGlobalRemove>(remove_shader_global);
    d.on<proto::method::projectTypes>(list_types);
    d.on<proto::method::classInfo>(
        [&plugin](const proto::ClassInfoRequest &req) { return class_info(plugin, req); });
}

} // namespace xo
