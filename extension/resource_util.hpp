// Helpers that the resource and animation handlers share. They port the
// property and resource helpers of Xogot/Mac/XogotRemoteControl.swift
// (publicPropertyInfos, editorVisiblePropertyInfos, instantiateResource,
// saveResource, workflowColor, ...).
//
// Everything here runs on the main thread.
#pragma once

#include <string>
#include <vector>

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/dictionary.hpp>

#include "xo_protocol.hpp"

namespace xo::res {

/// The property list of an object without names that start with "_" and
/// without duplicates, sorted by name. With `editor_only`, only the
/// properties that the inspector shows (PROPERTY_USAGE_EDITOR).
std::vector<godot::Dictionary> property_infos(godot::Object *object, bool editor_only);

/// The property info with this name, or an empty Dictionary.
godot::Dictionary find_property(godot::Object *object, const std::string &name);

/// XPropInfo.getUserVisibleName: the type name to show for a property.
std::string user_visible_type(const godot::Dictionary &info);

/// One property info in the protocol form.
proto::NodePropertyInfo property_info(const godot::Dictionary &info);

/// The text of a value (Variant.description in Swift). Nil gives "".
std::string value_description(const godot::Variant &value);

/// The Godot text literal of a value, clipped to 2048 characters
/// (GameAutomation.variantString in Swift).
std::string value_literal(const godot::Variant &value);

/// True when the class is Resource or inherits from it.
bool is_resource_class(const std::string &type);

/// Makes a new resource of a class. Fails with the Swift messages
/// ("Unknown class: X", "Class is not a Resource: X", ...).
godot::Ref<godot::Resource> instantiate_resource(const std::string &type);

/// The resource types that an Object property accepts (its class name, or
/// the comma-separated hint string).
std::vector<std::string> expected_resource_types(const godot::Dictionary &info);

/// True when the resource has one of the types (a class or a script class).
bool resource_matches(const godot::Ref<godot::Resource> &resource, const std::vector<std::string> &types);

/// Fails unless the resource fits the property:
/// "Resource type 'X' is incompatible with property 'p'".
void check_resource_fits(const godot::Ref<godot::Resource> &resource, const godot::Dictionary &info,
                         const std::string &property);

/// Fails when Godot would store a zeroed value because the new value has an
/// unrelated type to the old value (checkAssignable).
void check_assignable(const godot::Variant &new_value, const godot::Variant &old_value, const std::string &property,
                      godot::Object *object);

/// Loads a resource. Fails with "Could not load resource: <path>".
godot::Ref<godot::Resource> load_resource(const std::string &path);

/// Saves a resource with FLAG_CHANGE_PATH, makes its folder, and tells the
/// editor about the file.
void save_resource(const godot::Ref<godot::Resource> &resource, const std::string &path);

/// Tells the editor that a file was written or removed. When the folder is
/// not known to the editor yet, it starts a scan.
void notify_file_changed(const std::string &path);

/// A path for a resource file: res:// inside the project. Fails otherwise.
std::string project_resource_path(const std::string &raw);

/// workflowColor: "#rrggbb", a Color(...) literal or "r,g,b[,a]".
godot::Color parse_color(const std::string &text);

} // namespace xo::res
