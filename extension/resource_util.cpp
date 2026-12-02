#include "resource_util.hpp"

#include <algorithm>
#include <set>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_file_system_directory.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "editor_util.hpp"
#include "game_automation.hpp"

using namespace godot;

namespace xo::res {

std::vector<Dictionary> property_infos(Object *object, bool editor_only) {
    const TypedArray<Dictionary> list = object->get_property_list();
    std::vector<Dictionary> out;
    std::set<std::string> seen;
    for (int64_t i = 0; i < list.size(); ++i) {
        Dictionary info = list[i];
        const std::string name = to_std(String(info["name"]));
        if (name.empty() || name[0] == '_')
            continue;
        if (editor_only && (int64_t(info["usage"]) & PROPERTY_USAGE_EDITOR) == 0)
            continue;
        if (!seen.insert(name).second)
            continue;
        out.push_back(info);
    }
    std::stable_sort(out.begin(), out.end(), [](const Dictionary &a, const Dictionary &b) {
        return String(a["name"]).nocasecmp_to(String(b["name"])) < 0;
    });
    return out;
}

Dictionary find_property(Object *object, const std::string &name) {
    const TypedArray<Dictionary> list = object->get_property_list();
    const String n = to_godot(name);
    for (int64_t i = 0; i < list.size(); ++i) {
        Dictionary info = list[i];
        if (String(info["name"]) == n)
            return info;
    }
    return Dictionary();
}

std::string user_visible_type(const Dictionary &info) {
    const auto type = static_cast<Variant::Type>(int64_t(info["type"]));
    const String class_name = info["class_name"];
    const int64_t usage = info["usage"];
    const int64_t hint = info["hint"];
    const String hint_string = info["hint_string"];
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

proto::NodePropertyInfo property_info(const Dictionary &info) {
    proto::NodePropertyInfo p;
    p.name = to_std(String(info["name"]));
    p.type = user_visible_type(info);
    p.class_name = to_std(String(info["class_name"]));
    p.hint = std::to_string(int64_t(info["hint"]));
    p.hint_string = to_std(String(info["hint_string"]));
    p.usage = int64_t(info["usage"]);
    return p;
}

std::string value_description(const Variant &value) {
    if (value.get_type() == Variant::NIL ||
        (value.get_type() == Variant::OBJECT && Object::cast_to<Object>(value) == nullptr))
        return "";
    return to_std(String(value));
}

std::string value_literal(const Variant &value) { return game::variant_string(value); }

bool is_resource_class(const std::string &type) {
    ClassDBSingleton *db = ClassDBSingleton::get_singleton();
    const StringName cls = to_godot(type);
    return type == "Resource" || (db->class_exists(cls) && db->is_parent_class(cls, "Resource"));
}

Ref<Resource> instantiate_resource(const std::string &raw) {
    const std::string type = trim(raw);
    if (type.empty())
        fail("Resource type may not be empty");
    ClassDBSingleton *db = ClassDBSingleton::get_singleton();
    const StringName cls = to_godot(type);
    if (!db->class_exists(cls))
        fail("Unknown class: " + type);
    if (!is_resource_class(type))
        fail("Class is not a Resource: " + type);
    if (!db->can_instantiate(cls))
        fail("Resource type is abstract or not instantiable: " + type);
    const Variant made = db->instantiate(cls);
    Ref<Resource> resource = made;
    if (resource.is_null())
        fail("Could not instantiate resource type: " + type);
    return resource;
}

std::vector<std::string> expected_resource_types(const Dictionary &info) {
    const String class_name = info["class_name"];
    const String raw = class_name.is_empty() ? String(info["hint_string"]) : class_name;
    std::vector<std::string> out;
    const PackedStringArray parts = raw.split(",", false);
    for (int64_t i = 0; i < parts.size(); ++i) {
        const std::string t = trim(to_std(parts[i]));
        if (!t.empty())
            out.push_back(t);
    }
    return out;
}

bool resource_matches(const Ref<Resource> &resource, const std::vector<std::string> &types) {
    ClassDBSingleton *db = ClassDBSingleton::get_singleton();
    const StringName resource_class = resource->get_class();
    for (const auto &type : types) {
        const StringName expected = to_godot(type);
        if (db->class_exists(expected)) {
            if (resource->is_class(to_godot(type)) || db->is_parent_class(resource_class, expected))
                return true;
            continue;
        }
        // A script class (class_name): look at the script and its bases.
        Ref<Script> script = resource->get_script();
        while (script.is_valid()) {
            if (has_method(script.ptr(), "get_global_name") && String(script->get_global_name()) == to_godot(type))
                return true;
            script = script->get_base_script();
        }
    }
    return false;
}

void check_resource_fits(const Ref<Resource> &resource, const Dictionary &info, const std::string &property) {
    const auto types = expected_resource_types(info);
    if (!types.empty() && !resource_matches(resource, types))
        fail("Resource type '" + to_std(resource->get_class()) + "' is incompatible with property '" + property + "'");
}

Ref<Resource> load_resource(const std::string &path) {
    Ref<Resource> resource;
    if (ResourceLoader::get_singleton()->exists(to_godot(path)))
        resource = ResourceLoader::get_singleton()->load(to_godot(path), "", ResourceLoader::CACHE_MODE_REUSE);
    if (resource.is_null())
        fail("Could not load resource: " + path);
    return resource;
}

void save_resource(const Ref<Resource> &resource, const std::string &path) {
    const String dir = to_godot(path).get_base_dir();
    if (!DirAccess::dir_exists_absolute(dir) && DirAccess::make_dir_recursive_absolute(dir) != OK)
        fail("Could not create folder: " + to_std(dir));
    const Error rc = ResourceSaver::get_singleton()->save(resource, to_godot(path), ResourceSaver::FLAG_CHANGE_PATH);
    if (rc != OK)
        fail("Could not save resource " + path + ": error " + std::to_string(int(rc)));
    notify_file_changed(path);
}

void notify_file_changed(const std::string &path) { update_file(path); }

std::string project_resource_path(const std::string &raw) {
    const std::string path = res_path(raw);
    ensure_inside_project(path);
    return path;
}

Color parse_color(const std::string &text) {
    const std::string t = trim(text);
    const String g = to_godot(t);
    if (!t.empty() && (t[0] == '#' || Color::html_is_valid(g))) {
        if (!Color::html_is_valid(g))
            fail("Invalid color '" + text + "'");
        return Color::html(g);
    }
    const Variant v = UtilityFunctions::str_to_var(g);
    if (v.get_type() == Variant::COLOR)
        return v;
    std::vector<double> parts;
    const PackedStringArray split = g.split(",");
    bool numbers = true;
    for (int64_t i = 0; i < split.size(); ++i) {
        const String p = split[i].strip_edges();
        if (!p.is_valid_float()) {
            numbers = false;
            break;
        }
        parts.push_back(p.to_float());
    }
    if (numbers && (parts.size() == 3 || parts.size() == 4))
        return Color(parts[0], parts[1], parts[2], parts.size() == 4 ? parts[3] : 1.0);
    fail("Invalid color '" + text + "'; use #rrggbb, r,g,b[,a], or Color(...)");
}

/// Godot writes a zero value when a property gets an unrelated type. Allow
/// the conversions that Godot does, and refuse the others (checkAssignable).
void check_assignable(const Variant &new_value, const Variant &old_value, const std::string &property,
                      Object *object) {
    const Variant::Type from = new_value.get_type();
    const Variant::Type to = old_value.get_type();
    if (from == to || to == Variant::NIL || from == Variant::NIL || from == Variant::OBJECT || to == Variant::OBJECT)
        return;
    auto in = [](Variant::Type t, std::initializer_list<Variant::Type> set) {
        return std::find(set.begin(), set.end(), t) != set.end();
    };
    auto packed_or_array = [&](Variant::Type t) {
        return t == Variant::ARRAY || (t >= Variant::PACKED_BYTE_ARRAY && t < Variant::VARIANT_MAX);
    };
    const auto numeric = {Variant::BOOL, Variant::INT, Variant::FLOAT};
    const auto textual = {Variant::STRING, Variant::STRING_NAME, Variant::NODE_PATH};
    if ((in(from, numeric) && in(to, numeric)) || (in(from, textual) && in(to, textual)) ||
        (packed_or_array(from) && packed_or_array(to)))
        return;
    const std::pair<Variant::Type, Variant::Type> int_vectors[] = {{Variant::VECTOR2, Variant::VECTOR2I},
                                                                   {Variant::VECTOR3, Variant::VECTOR3I},
                                                                   {Variant::VECTOR4, Variant::VECTOR4I},
                                                                   {Variant::RECT2, Variant::RECT2I}};
    for (const auto &pair : int_vectors) {
        if ((from == pair.first && to == pair.second) || (from == pair.second && to == pair.first))
            return;
    }
    fail("'" + property + "' on " + to_std(object->get_class()) + " is " + to_std(Variant::get_type_name(to)) +
         ", but the value parsed as " + to_std(Variant::get_type_name(from)) +
         " (Godot would store a zeroed value rather than fail). Check the quoting: strings need "
         "'\"text\"', structured values must be unquoted like 'Vector2(50, 60)'.");
}

} // namespace xo::res
