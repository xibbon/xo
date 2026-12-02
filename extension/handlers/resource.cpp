// resource requests (port of resourceInfo, resourceSearch, resourceLoad,
// resourceSet, resourceCreate, resourceUpdate and resourceDelete in
// Xogot/Mac/XogotRemoteControl.swift, and of curveSet, environmentCreate,
// gradientTextureCreate, noiseTextureCreate and resourceInline in
// XogotRemoteControl+Workflows.swift).
//
// resourceSet and resourceInline change the edited scene with one undoable
// editor action. The other requests write resource files; they are not in
// the undo history (the same as Swift).
#include <algorithm>
#include <functional>
#include <set>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/curve.hpp>
#include <godot_cpp/classes/curve2d.hpp>
#include <godot_cpp/classes/curve3d.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_file_system_directory.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/gradient.hpp>
#include <godot_cpp/classes/gradient_texture2d.hpp>
#include <godot_cpp/classes/noise_texture2d.hpp>
#include <godot_cpp/classes/procedural_sky_material.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/sky.hpp>

#include "../editor_util.hpp"
#include "../resource_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

// ---------------------------------------------------------------------------
// Inspection

proto::ResourceInfoResult resource_info(const proto::ResourceInfoRequest &req) {
    const std::string type = trim(req.type_name);
    if (type.empty())
        fail("Type name may not be empty");
    ClassDBSingleton *db = ClassDBSingleton::get_singleton();
    const StringName cls = to_godot(type);
    if (!db->class_exists(cls))
        fail("Unknown class: " + type);
    if (!res::is_resource_class(type))
        fail("Class is not a Resource: " + type);

    proto::ResourceInfoResult r;
    r.type = type;
    r.parent_class = to_std(String(db->get_parent_class(cls)));
    r.can_instantiate = db->can_instantiate(cls);
    // The extension API has no ClassDB.is_virtual; a virtual class cannot be
    // instantiated, so can_instantiate covers it.
    r.is_abstract = !r.can_instantiate;
    if (r.can_instantiate) {
        Ref<Resource> resource = res::instantiate_resource(type);
        for (const Dictionary &info : res::property_infos(resource.ptr(), true))
            r.properties.push_back(res::property_info(info));
    }
    r.property_count = static_cast<std::int64_t>(r.properties.size());
    if (r.is_abstract) {
        // concreteResourceSubclasses: every class below `type` that can be made.
        std::vector<std::string> found;
        std::set<std::string> seen;
        std::function<void(const std::string &)> visit = [&](const std::string &candidate) {
            if (!seen.insert(candidate).second)
                return;
            const StringName c = to_godot(candidate);
            if (!db->class_exists(c) || !res::is_resource_class(candidate))
                return;
            if (db->can_instantiate(c))
                found.push_back(candidate);
            const PackedStringArray below = db->get_inheriters_from_class(c);
            for (int64_t i = 0; i < below.size(); ++i)
                visit(to_std(below[i]));
        };
        const PackedStringArray below = db->get_inheriters_from_class(cls);
        for (int64_t i = 0; i < below.size(); ++i)
            visit(to_std(below[i]));
        std::sort(found.begin(), found.end(), [](const std::string &a, const std::string &b) {
            return to_godot(a).nocasecmp_to(to_godot(b)) < 0;
        });
        if (!found.empty())
            r.concrete_subclasses = found;
    }
    return r;
}

/// listProjectResources: every file that the editor knows as a resource.
/// Swift reads the folders with DirAccess; here the editor file system gives
/// the files and their types.
std::vector<proto::ResourceSearchEntry> project_resources() {
    EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
    EditorFileSystemDirectory *top = fs != nullptr ? fs->get_filesystem() : nullptr;
    if (top == nullptr)
        fail("Could not enumerate project files");
    std::vector<proto::ResourceSearchEntry> out;
    std::function<void(EditorFileSystemDirectory *)> walk = [&](EditorFileSystemDirectory *dir) {
        for (int32_t i = 0; i < dir->get_file_count(); ++i) {
            const std::string type = to_std(String(dir->get_file_type(i)));
            if (!type.empty())
                out.push_back({to_std(dir->get_file_path(i)), type});
        }
        for (int32_t i = 0; i < dir->get_subdir_count(); ++i)
            walk(dir->get_subdir(i));
    };
    walk(top);
    std::sort(out.begin(), out.end(), [](const proto::ResourceSearchEntry &a, const proto::ResourceSearchEntry &b) {
        return to_godot(a.path).nocasecmp_to(to_godot(b.path)) < 0;
    });
    return out;
}

proto::ResourceSearchResult resource_search(const proto::ResourceSearchRequest &req) {
    const std::string type = trim(req.type);
    const String path = to_godot(trim(req.path));
    const std::string base = trim(req.base.value_or(""));
    ClassDBSingleton *db = ClassDBSingleton::get_singleton();
    proto::ResourceSearchResult r;
    for (auto &entry : project_resources()) {
        if (!type.empty() && entry.type != type)
            continue;
        if (!base.empty() && entry.type != base &&
            !db->is_parent_class(to_godot(entry.type), to_godot(base)))
            continue;
        if (!path.is_empty() && to_godot(entry.path).findn(path) < 0)
            continue;
        r.resources.push_back(std::move(entry));
    }
    return r;
}

proto::ResourceLoadResult resource_load(const proto::ResourceLoadRequest &req) {
    const std::string path = res_path(req.path);
    Ref<Resource> resource = res::load_resource(path);
    proto::ResourceLoadResult r;
    r.path = path;
    r.type = to_std(resource->get_class());
    for (const Dictionary &info : res::property_infos(resource.ptr(), true)) {
        const String name = info["name"];
        r.properties.push_back(
            {to_std(name), res::user_visible_type(info), res::value_description(resource->get(name))});
    }
    return r;
}

// ---------------------------------------------------------------------------
// Resource properties on a node

struct NodeProperty {
    Node *root;
    Node *node;
    std::string node_path;
    std::string property;
    Dictionary info;
};

/// The checks of resourceSet: the node, the property, and that the property
/// holds an Object.
NodeProperty resource_property(const std::string &raw_path, const std::string &raw_property) {
    NodeProperty p;
    p.root = edited_scene_root();
    p.node_path = trim(raw_path);
    p.property = trim(raw_property);
    if (p.property.empty())
        fail("Property name may not be empty");
    p.node = resolve_node(p.node_path, p.root);
    if (p.node == nullptr)
        fail("Could not resolve node path: " + p.node_path);
    ensure_instance_edit_will_save(p.node, p.root);
    for (const Dictionary &info : res::property_infos(p.node, false)) {
        if (to_std(String(info["name"])) == p.property) {
            p.info = info;
            break;
        }
    }
    if (p.info.is_empty())
        fail("Unknown property name '" + p.property + "'");
    if (int64_t(p.info["type"]) != Variant::OBJECT)
        fail("Property '" + p.property + "' does not accept a Resource");
    return p;
}

void assign_resource(const NodeProperty &p, const Ref<Resource> &resource, const std::string &action_name) {
    const StringName name = to_godot(p.property);
    const Variant old_value = p.node->get(name);
    const Variant new_value = resource.is_valid() ? Variant(resource) : Variant();
    UndoAction action(action_name, p.root);
    action->add_do_property(p.node, name, new_value);
    action->add_undo_property(p.node, name, old_value);
    action.commit();
    EditorInterface::get_singleton()->mark_scene_as_unsaved();
}

proto::ResourceSetResult resource_set(const proto::ResourceSetRequest &req) {
    const int provided = int(req.resource_path.has_value()) + int(req.clear) + int(req.new_type.has_value());
    // The Swift server checks the property name before this count.
    if (trim(req.property_name).empty())
        fail("Property name may not be empty");
    if (provided != 1)
        fail("Provide exactly one of RESOURCE_PATH, --clear, or --new TYPE");
    const NodeProperty p = resource_property(req.node_path, req.property_name);

    Ref<Resource> resource;
    std::optional<std::string> resource_path;
    if (req.new_type) {
        resource = res::instantiate_resource(*req.new_type);
        res::check_resource_fits(resource, p.info, p.property);
    } else if (req.resource_path) {
        const std::string path = res_path(*req.resource_path);
        resource = res::load_resource(path);
        res::check_resource_fits(resource, p.info, p.property);
        resource_path = path;
    }
    assign_resource(p, resource, "Set resource " + p.property);

    proto::ResourceSetResult r;
    r.node_path = p.node_path;
    r.property_name = p.property;
    r.resource_path = resource_path;
    if (resource.is_valid())
        r.resource_type = to_std(resource->get_class());
    return r;
}

/// The value of one property from its text. A res:// value of an Object
/// property loads that resource. Fails when the value does not fit the
/// property, before anything changes.
Variant property_value(Object *object, const Dictionary &info, const std::string &name, const std::string &raw_value) {
    const bool is_object = int64_t(info["type"]) == Variant::OBJECT;
    const std::string value_text = trim(raw_value);
    Variant value;
    if (is_object && (value_text.rfind("res://", 0) == 0 || value_text.rfind("user://", 0) == 0)) {
        Ref<Resource> loaded;
        if (ResourceLoader::get_singleton()->exists(to_godot(value_text)))
            loaded = ResourceLoader::get_singleton()->load(to_godot(value_text), "", ResourceLoader::CACHE_MODE_REUSE);
        if (loaded.is_null())
            fail("Could not load resource for '" + name + "': " + value_text);
        res::check_resource_fits(loaded, info, name);
        value = loaded;
    } else {
        value = parse_variant(raw_value, name);
    }
    if (is_object && value.get_type() != Variant::OBJECT && value.get_type() != Variant::NIL)
        fail("Property '" + name + "' needs a resource path, such as res://textures/albedo.png");
    res::check_assignable(value, object->get(to_godot(name)), name, object);
    return value;
}

/// Sets the values. When Godot refuses a resource, puts back the old values
/// and fails, so a failed request changes nothing.
void set_values(Object *object, const std::vector<std::pair<std::string, Variant>> &values) {
    std::vector<std::pair<StringName, Variant>> old_values;
    for (const auto &[name, value] : values) {
        const StringName property = to_godot(name);
        old_values.emplace_back(property, object->get(property));
        object->set(property, value);
        if (value.get_type() == Variant::OBJECT && Object::cast_to<Resource>(value) != nullptr) {
            const Variant stored = object->get(property);
            if (stored.get_type() != Variant::OBJECT || Object::cast_to<Object>(stored) != Object::cast_to<Object>(value)) {
                for (auto it = old_values.rbegin(); it != old_values.rend(); ++it)
                    object->set(it->first, it->second);
                fail("Could not assign resource to '" + name + "'");
            }
        }
    }
}

/// resourceInline. Swift makes two undo actions (the new resource, then its
/// properties). Here the properties are set on the new resource first, so one
/// action assigns the configured resource.
proto::ResourceSetResult resource_inline(const proto::ResourceInlineRequest &req) {
    if (trim(req.property_name).empty())
        fail("Property name may not be empty");
    const NodeProperty p = resource_property(req.node_path, req.property_name);
    Ref<Resource> resource = res::instantiate_resource(req.type);
    res::check_resource_fits(resource, p.info, p.property);
    std::vector<std::pair<std::string, Variant>> values;
    for (const auto &[name, raw] : req.properties) {
        const Dictionary info = res::find_property(resource.ptr(), name);
        if (info.is_empty())
            fail(to_std(resource->get_class()) + " has no property '" + name + "'");
        values.emplace_back(name, property_value(resource.ptr(), info, name, raw));
    }
    set_values(resource.ptr(), values);
    assign_resource(p, resource, "Set resource " + p.property);

    proto::ResourceSetResult r;
    r.node_path = p.node_path;
    r.property_name = p.property;
    r.resource_type = to_std(resource->get_class());
    return r;
}

// ---------------------------------------------------------------------------
// Resource files

/// applyResourceProperties: sets NAME=VALUE pairs on a resource. All values
/// are checked before the first one is set.
std::vector<std::string> apply_properties(const std::map<std::string, std::string> &properties,
                                          const Ref<Resource> &resource) {
    std::vector<Dictionary> infos = res::property_infos(resource.ptr(), false);
    std::vector<std::pair<std::string, Variant>> values;
    for (const auto &[raw_name, raw_value] : properties) {
        const std::string name = trim(raw_name);
        if (name.empty())
            fail("Resource property name may not be empty");
        auto it = std::find_if(infos.begin(), infos.end(),
                               [&](const Dictionary &d) { return to_std(String(d["name"])) == name; });
        if (it == infos.end())
            fail("Unknown resource property '" + name + "'");
        values.emplace_back(name, property_value(resource.ptr(), *it, name, raw_value));
    }
    set_values(resource.ptr(), values);
    std::vector<std::string> changed;
    for (const auto &entry : values)
        changed.push_back(entry.first);
    return changed;
}

void ensure_new_file(const std::string &path) {
    if (FileAccess::file_exists(to_godot(path)))
        fail("Resource already exists: " + path);
}

proto::ResourceMutationResult mutation(const std::string &path, const std::string &type,
                                       std::vector<std::string> changed) {
    proto::ResourceMutationResult r;
    r.path = path;
    r.type = type;
    r.changed_properties = std::move(changed);
    return r;
}

proto::ResourceMutationResult resource_create(const proto::ResourceCreateRequest &req) {
    const std::string path = res::project_resource_path(req.path);
    ensure_new_file(path);
    Ref<Resource> resource = res::instantiate_resource(req.type);
    auto changed = apply_properties(req.properties, resource);
    res::save_resource(resource, path);
    return mutation(path, to_std(resource->get_class()), std::move(changed));
}

proto::ResourceMutationResult resource_update(const proto::ResourceUpdateRequest &req) {
    const std::string path = res::project_resource_path(req.path);
    if (req.properties.empty())
        fail("Provide at least one property to update");
    Ref<Resource> resource = res::load_resource(path);
    auto changed = apply_properties(req.properties, resource);
    res::save_resource(resource, path);
    return mutation(path, to_std(resource->get_class()), std::move(changed));
}

proto::ResourceMutationResult resource_delete(const proto::ResourceDeleteRequest &req) {
    const std::string path = res::project_resource_path(req.path);
    if (!FileAccess::file_exists(to_godot(path)))
        fail("Resource does not exist: " + path);
    std::optional<std::string> type;
    EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
    if (fs != nullptr && !fs->get_file_type(to_godot(path)).is_empty())
        type = to_std(String(fs->get_file_type(to_godot(path))));
    else if (ResourceLoader::get_singleton()->exists(to_godot(path))) {
        Ref<Resource> loaded = ResourceLoader::get_singleton()->load(to_godot(path));
        if (loaded.is_valid())
            type = to_std(loaded->get_class());
    }
    if (DirAccess::remove_absolute(to_godot(global_path(path))) != OK)
        fail("Could not delete " + path);
    res::notify_file_changed(path);
    proto::ResourceMutationResult r;
    r.path = path;
    r.type = type;
    return r;
}

// ---------------------------------------------------------------------------
// Resource graph inspection (resourceInspect)

constexpr std::int64_t kMaxInspectDepth = 3;
constexpr std::size_t kMaxInspectResources = 32;
constexpr std::size_t kMaxInspectProps = 64;
constexpr std::size_t kMaxInspectContainerEntries = 64;
constexpr std::size_t kMaxInspectValues = 512;
constexpr int kMaxInspectNesting = 8;
constexpr std::size_t kMaxInspectStringLen = 1024;
constexpr std::size_t kMaxInspectTruncations = 32;
constexpr std::size_t kMaxInspectResultBytes = 65536;

struct GraphWalker {
    std::int64_t max_depth = 2;
    std::map<std::uint64_t, std::size_t> id_to_index;
    std::vector<proto::ResourceGraphResource> resources;
    std::vector<proto::ResourceGraphTruncation> truncations;
    std::size_t value_count = 0;

    void add_truncation(const std::string &location, const std::string &reason) {
        if (truncations.size() < kMaxInspectTruncations)
            truncations.push_back({location, reason});
    }

    std::string clip_str(const std::string &s, const std::string &loc) {
        if (s.size() <= kMaxInspectStringLen)
            return s;
        add_truncation(loc, "string length limit (" + std::to_string(kMaxInspectStringLen) + ")");
        std::size_t cut = kMaxInspectStringLen;
        while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80)
            --cut;
        return s.substr(0, cut) + "...";
    }

    std::optional<std::string> visit_resource(Resource *res, std::int64_t depth, const std::string &loc) {
        if (res == nullptr)
            return std::nullopt;
        const std::uint64_t oid = static_cast<std::uint64_t>(res->get_instance_id());
        if (auto it = id_to_index.find(oid); it != id_to_index.end()) {
            resources[it->second].reference_count++;
            return resources[it->second].id;
        }
        if (resources.size() >= kMaxInspectResources) {
            add_truncation("resources", "resource limit (" + std::to_string(kMaxInspectResources) + ")");
            return std::nullopt;
        }
        const std::size_t idx = resources.size();
        const std::string rid = "r" + std::to_string(idx + 1);
        id_to_index[oid] = idx;
        proto::ResourceGraphResource entry;
        entry.id = rid;
        entry.type = to_std(res->get_class());
        entry.path = to_std(res->get_path());
        entry.reference_count = 1;
        if (res->get_script().get_type() == Variant::OBJECT && Object::cast_to<Object>(res->get_script()) != nullptr) {
            entry.omitted = "scripted";
            resources.push_back(std::move(entry));
            return rid;
        }
        if (depth > max_depth) {
            entry.omitted = "depth";
            resources.push_back(std::move(entry));
            return rid;
        }
        resources.push_back(std::move(entry));

        // Instantiate default object once to prioritize non-default properties.
        Ref<Resource> defaults;
        ClassDBSingleton *db = ClassDBSingleton::get_singleton();
        const String cls = res->get_class();
        if (db->class_exists(cls) && db->can_instantiate(cls)) {
            Variant inst = db->instantiate(cls);
            if (inst.get_type() == Variant::OBJECT)
                defaults = Ref<Resource>(Object::cast_to<Resource>(static_cast<Object *>(inst)));
        }

        struct PropEntry {
            std::string name;
            Dictionary info;
            Variant val;
            bool differs = true;
        };
        const TypedArray<Dictionary> plist = res->get_property_list();
        std::vector<PropEntry> props;
        for (int64_t i = 0; i < plist.size(); ++i) {
            const Dictionary d = plist[i];
            const int64_t usage = d.get("usage", 0);
            if (!(usage & PROPERTY_USAGE_STORAGE) && !(usage & PROPERTY_USAGE_EDITOR))
                continue;
            const std::string name = to_std(String(d.get("name", "")));
            if (name.empty() || name[0] == '_' || name == "script" || name == "resource_path" ||
                name == "resource_local_to_scene")
                continue;
            const Variant val = res->get(StringName(to_godot(name)));
            bool differs = true;
            if (defaults.is_valid()) {
                const Variant def = defaults->get(StringName(to_godot(name)));
                differs = (val != def);
            }
            props.push_back({name, d, val, differs});
        }
        std::stable_sort(props.begin(), props.end(),
                         [](const PropEntry &a, const PropEntry &b) { return a.differs && !b.differs; });

        std::vector<proto::ResourceGraphProperty> out_props;
        if (props.size() > kMaxInspectProps)
            add_truncation(rid, "property limit (" + std::to_string(kMaxInspectProps) + ")");
        const std::size_t prop_limit = std::min(props.size(), kMaxInspectProps);
        for (std::size_t i = 0; i < prop_limit; ++i) {
            const PropEntry &pe = props[i];
            const std::string ploc = rid + "." + pe.name;
            proto::ResourceGraphProperty gp;
            gp.name = pe.name;
            const Variant::Type vt = pe.val.get_type();
            if (vt == Variant::CALLABLE) {
                gp.type = "Callable";
                gp.omitted = "callable";
            } else if (vt == Variant::SIGNAL) {
                gp.type = "Signal";
                gp.omitted = "signal";
            } else if (vt == Variant::RID) {
                gp.type = "RID";
                gp.omitted = "rid";
            } else if (vt == Variant::OBJECT) {
                Object *obj = pe.val;
                if (obj == nullptr) {
                    gp.type = "Object";
                    gp.value = "null";
                } else if (auto *child_res = Object::cast_to<Resource>(obj)) {
                    gp.type = to_std(child_res->get_class());
                    if (depth >= max_depth) {
                        gp.omitted = "depth";
                    } else if (auto ref_id = visit_resource(child_res, depth + 1, ploc)) {
                        gp.ref = *ref_id;
                    } else {
                        gp.omitted = "limit";
                    }
                } else {
                    gp.type = to_std(obj->get_class());
                    gp.omitted = "object";
                }
            } else if (value_count >= kMaxInspectValues) {
                gp.type = variant_type_name(pe.val);
                gp.omitted = "limit";
                add_truncation(ploc, "value limit (" + std::to_string(kMaxInspectValues) + ")");
            } else {
                gp.type = variant_type_name(pe.val);
                gp.value = format_value(pe.val, depth, 0, ploc);
            }
            out_props.push_back(std::move(gp));
        }
        resources[idx].properties = std::move(out_props);
        return rid;
    }

    std::string format_value(const Variant &v, std::int64_t depth, int nesting, const std::string &loc) {
        if (++value_count > kMaxInspectValues) {
            add_truncation(loc, "value limit (" + std::to_string(kMaxInspectValues) + ")");
            return "<omitted:limit>";
        }
        const Variant::Type vt = v.get_type();
        if (vt == Variant::CALLABLE)
            return "<omitted:callable>";
        if (vt == Variant::SIGNAL)
            return "<omitted:signal>";
        if (vt == Variant::RID)
            return "<omitted:rid>";
        if (vt == Variant::OBJECT) {
            Object *obj = v;
            if (obj == nullptr)
                return "null";
            if (auto *r = Object::cast_to<Resource>(obj)) {
                if (depth >= max_depth)
                    return "<omitted:depth>";
                if (auto id = visit_resource(r, depth + 1, loc))
                    return "ref:" + *id;
                return "<omitted:limit>";
            }
            return "<" + to_std(obj->get_class()) + ">";
        }
        if (vt == Variant::ARRAY) {
            if (nesting >= kMaxInspectNesting) {
                add_truncation(loc, "nesting limit (" + std::to_string(kMaxInspectNesting) + ")");
                return "<omitted:nesting>";
            }
            const Array arr = v;
            const std::size_t n = static_cast<std::size_t>(arr.size());
            const std::size_t take = std::min(n, kMaxInspectContainerEntries);
            if (n > kMaxInspectContainerEntries)
                add_truncation(loc, "container entry limit (" + std::to_string(kMaxInspectContainerEntries) + ")");
            std::string out = "[";
            for (std::size_t i = 0; i < take; ++i) {
                if (i > 0)
                    out += ", ";
                out += format_value(arr[static_cast<int64_t>(i)], depth, nesting + 1, loc);
            }
            if (n > take)
                out += ", ... (" + std::to_string(n - take) + " more)";
            out += "]";
            return clip_str(out, loc);
        }
        if (vt == Variant::DICTIONARY) {
            if (nesting >= kMaxInspectNesting) {
                add_truncation(loc, "nesting limit (" + std::to_string(kMaxInspectNesting) + ")");
                return "<omitted:nesting>";
            }
            const Dictionary dict = v;
            const Array keys = dict.keys();
            const std::size_t n = static_cast<std::size_t>(keys.size());
            const std::size_t take = std::min(n, kMaxInspectContainerEntries);
            if (n > kMaxInspectContainerEntries)
                add_truncation(loc, "container entry limit (" + std::to_string(kMaxInspectContainerEntries) + ")");
            std::string out = "{";
            for (std::size_t i = 0; i < take; ++i) {
                if (i > 0)
                    out += ", ";
                const Variant k = keys[static_cast<int64_t>(i)];
                out += format_value(k, depth, nesting + 1, loc) + ": " +
                       format_value(dict[k], depth, nesting + 1, loc);
            }
            if (n > take)
                out += ", ... (" + std::to_string(n - take) + " more)";
            out += "}";
            return clip_str(out, loc);
        }
        // Cut packed arrays before var_to_str renders megabytes of vertices/bytes.
        auto packed_size = [&]() -> std::optional<std::size_t> {
            switch (vt) {
            case Variant::PACKED_BYTE_ARRAY:
                return static_cast<std::size_t>(PackedByteArray(v).size());
            case Variant::PACKED_INT32_ARRAY:
                return static_cast<std::size_t>(PackedInt32Array(v).size());
            case Variant::PACKED_INT64_ARRAY:
                return static_cast<std::size_t>(PackedInt64Array(v).size());
            case Variant::PACKED_FLOAT32_ARRAY:
                return static_cast<std::size_t>(PackedFloat32Array(v).size());
            case Variant::PACKED_FLOAT64_ARRAY:
                return static_cast<std::size_t>(PackedFloat64Array(v).size());
            case Variant::PACKED_STRING_ARRAY:
                return static_cast<std::size_t>(PackedStringArray(v).size());
            case Variant::PACKED_VECTOR2_ARRAY:
                return static_cast<std::size_t>(PackedVector2Array(v).size());
            case Variant::PACKED_VECTOR3_ARRAY:
                return static_cast<std::size_t>(PackedVector3Array(v).size());
            case Variant::PACKED_COLOR_ARRAY:
                return static_cast<std::size_t>(PackedColorArray(v).size());
            case Variant::PACKED_VECTOR4_ARRAY:
                return static_cast<std::size_t>(PackedVector4Array(v).size());
            default:
                return std::nullopt;
            }
        };
        if (auto n = packed_size()) {
            if (*n > kMaxInspectContainerEntries) {
                add_truncation(loc, "packed array truncated (" + std::to_string(*n) + " items)");
                return variant_type_name(v) + "(size=" + std::to_string(*n) + ")";
            }
        }
        return clip_str(variant_text(v), loc);
    }
};

proto::ResourceInspectResult resource_inspect(const proto::ResourceInspectRequest &req) {
    const std::string node_path = trim(req.node_path.value_or(""));
    const std::string property = trim(req.property.value_or(""));
    const std::string rpath = trim(req.resource_path.value_or(""));
    const bool uses_node = !node_path.empty() || !property.empty();
    const bool uses_path = !rpath.empty();
    if (uses_node == uses_path)
        fail("Provide NODE and PROPERTY, or --path, not both");
    if (uses_node && (node_path.empty() || property.empty()))
        fail("Provide both NODE and PROPERTY");
    if (req.depth < 0 || req.depth > kMaxInspectDepth)
        fail("--depth must be 0 to " + std::to_string(kMaxInspectDepth));

    proto::ResourceInspectResult res;
    res.depth = req.depth;
    Ref<Resource> root_res;
    if (uses_node) {
        Node *root = edited_scene_root();
        Node *node = require_node(node_path, root);
        if (res::find_property(node, property).is_empty())
            fail("Node " + node_path + " has no property '" + property + "'");
        res.node_path = editor_path(root, node);
        res.property = property;
        const Variant v = node->get(StringName(to_godot(property)));
        if (v.get_type() == Variant::OBJECT) {
            Object *obj = v;
            if (obj != nullptr) {
                root_res = Ref<Resource>(Object::cast_to<Resource>(obj));
                if (root_res.is_null())
                    fail("Property '" + property + "' holds a " + to_std(obj->get_class()) + ", not a Resource");
            }
        } else if (v.get_type() != Variant::NIL) {
            fail("Property '" + property + "' is a " + variant_type_name(v) + ", not a Resource");
        }
    } else {
        const std::string p = res::project_resource_path(rpath);
        res.resource_path = p;
        root_res = res::load_resource(p);
    }

    if (root_res.is_valid()) {
        GraphWalker walker;
        walker.max_depth = req.depth;
        res.root = walker.visit_resource(root_res.ptr(), 0, "root");
        res.resources = std::move(walker.resources);
        res.truncations = std::move(walker.truncations);
    }
    const std::string serialized = json(res).dump();
    if (serialized.size() > kMaxInspectResultBytes)
        fail("Resource graph result is " + std::to_string(serialized.size()) + " bytes (limit " +
             std::to_string(kMaxInspectResultBytes) + "); retry with a lower --depth");
    return res;
}

// ---------------------------------------------------------------------------
// Resource builders (file or inline node property slot)

struct BuilderTarget {
    bool is_slot = false;
    bool overwrite = false;
    std::string path;
    NodeProperty slot_prop;
};

BuilderTarget resolve_builder_target(const std::optional<std::string> &raw_path,
                                     const std::optional<proto::ResourceSlot> &slot, bool overwrite,
                                     bool allow_existing_file) {
    const std::string p = trim(raw_path.value_or(""));
    const bool has_path = !p.empty();
    const bool has_slot = slot.has_value();
    if (has_path == has_slot)
        fail("Provide either a resource path or --node/--property, not both");
    BuilderTarget t;
    t.overwrite = overwrite;
    if (has_slot) {
        t.is_slot = true;
        t.slot_prop = resource_property(slot->node_path, slot->property);
        t.slot_prop.node_path = editor_path(t.slot_prop.root, t.slot_prop.node);
        return t;
    }
    t.path = res::project_resource_path(p);
    if (!allow_existing_file && !overwrite)
        ensure_new_file(t.path);
    return t;
}

proto::ResourceMutationResult finish_builder(const BuilderTarget &target, const Ref<Resource> &resource,
                                             const std::string &action_name, std::vector<std::string> changed) {
    if (target.is_slot) {
        res::check_resource_fits(resource, target.slot_prop.info, target.slot_prop.property);
        assign_resource(target.slot_prop, resource, action_name);
        proto::ResourceMutationResult r;
        r.path = "";
        r.type = to_std(resource->get_class());
        r.changed_properties = std::move(changed);
        r.node_path = target.slot_prop.node_path;
        r.property = target.slot_prop.property;
        return r;
    }
    const String gpath = to_godot(target.path);
    const bool was_cached = ResourceLoader::get_singleton()->has_cached(gpath);
    if (was_cached && resource->get_path() != gpath) {
        // Save without FLAG_CHANGE_PATH so Godot does not log "Another resource is loaded from path",
        // then replace the cached instance in place.
        const String dir = gpath.get_base_dir();
        if (!DirAccess::dir_exists_absolute(dir) && DirAccess::make_dir_recursive_absolute(dir) != OK)
            fail("Could not create folder: " + to_std(dir));
        const Error rc = ResourceSaver::get_singleton()->save(resource, gpath, 0);
        if (rc != OK)
            fail("Could not save resource " + target.path + ": error " + std::to_string(int(rc)));
        res::notify_file_changed(target.path);
        ResourceLoader::get_singleton()->load(gpath, "", ResourceLoader::CACHE_MODE_REPLACE);
    } else {
        res::save_resource(resource, target.path);
    }
    return mutation(target.path, to_std(resource->get_class()), std::move(changed));
}

proto::ResourceMutationResult curve_set(const proto::CurveSetRequest &req) {
    const BuilderTarget target = resolve_builder_target(req.path, req.slot, true, true);
    Ref<Resource> resource;
    if (target.is_slot) {
        const Variant cur = target.slot_prop.node->get(StringName(to_godot(target.slot_prop.property)));
        if (cur.get_type() == Variant::OBJECT) {
            if (auto *r = Object::cast_to<Resource>(static_cast<Object *>(cur)))
                resource = r->duplicate();
        }
        if (resource.is_null()) {
            const std::string type = req.type.value_or("");
            if (type != "Curve" && type != "Curve2D" && type != "Curve3D")
                fail("Property " + target.slot_prop.node_path + ":" + target.slot_prop.property +
                     " holds no curve; pass --type Curve, Curve2D, or Curve3D");
            resource = res::instantiate_resource(type);
        }
    } else if (FileAccess::file_exists(to_godot(target.path))) {
        resource = res::load_resource(target.path);
    } else {
        const std::string type = req.type.value_or("");
        if (type != "Curve" && type != "Curve2D" && type != "Curve3D")
            fail(target.path + " does not exist; pass --type Curve, Curve2D, or Curve3D to create it");
        resource = res::instantiate_resource(type);
    }
    if (req.points.empty())
        fail("Provide at least one point");
    auto all_have = [&](std::size_t n) {
        return std::all_of(req.points.begin(), req.points.end(), [n](const auto &p) { return p.size() >= n; });
    };
    if (auto *curve = Object::cast_to<Curve>(resource.ptr())) {
        if (!all_have(2))
            fail("Curve points need [x, y, leftTangent, rightTangent]");
        curve->clear_points();
        for (const auto &p : req.points)
            curve->add_point(Vector2(p[0], p[1]), p.size() > 2 ? p[2] : 0, p.size() > 3 ? p[3] : 0);
    } else if (auto *curve2 = Object::cast_to<Curve2D>(resource.ptr())) {
        if (!all_have(2))
            fail("Curve2D points need [x, y, inX, inY, outX, outY]");
        curve2->clear_points();
        for (const auto &p : req.points) {
            const Vector2 in = p.size() >= 4 ? Vector2(p[2], p[3]) : Vector2();
            const Vector2 out = p.size() >= 6 ? Vector2(p[4], p[5]) : Vector2();
            curve2->add_point(Vector2(p[0], p[1]), in, out);
        }
    } else if (auto *curve3 = Object::cast_to<Curve3D>(resource.ptr())) {
        if (!all_have(3))
            fail("Curve3D points need [x, y, z, inX, inY, inZ, outX, outY, outZ]");
        curve3->clear_points();
        for (const auto &p : req.points) {
            const Vector3 in = p.size() >= 6 ? Vector3(p[3], p[4], p[5]) : Vector3();
            const Vector3 out = p.size() >= 9 ? Vector3(p[6], p[7], p[8]) : Vector3();
            curve3->add_point(Vector3(p[0], p[1], p[2]), in, out);
        }
    } else {
        const std::string label = target.is_slot ? "Target" : target.path;
        fail(label + " is a " + to_std(resource->get_class()) + ", not a Curve, Curve2D, or Curve3D");
    }
    return finish_builder(target, resource, "Set Curve", {"points"});
}

proto::ResourceMutationResult environment_create(const proto::EnvironmentCreateRequest &req) {
    const BuilderTarget target = resolve_builder_target(req.path, req.slot, req.overwrite.value_or(false), false);
    Ref<Environment> env;
    env.instantiate();
    std::vector<std::string> changed = {"background_mode", "ambient_light_source", "tonemap_mode"};
    Ref<ProceduralSkyMaterial> sky_mat;
    auto make_sky = [&](Color top, Color horizon, Color ground_bottom, Color ground_horizon) {
        sky_mat.instantiate();
        sky_mat->set_sky_top_color(top);
        sky_mat->set_sky_horizon_color(horizon);
        sky_mat->set_ground_bottom_color(ground_bottom);
        sky_mat->set_ground_horizon_color(ground_horizon);
        Ref<Sky> sky;
        sky.instantiate();
        sky->set_material(sky_mat);
        env->set_sky(sky);
        env->set_background(Environment::BG_SKY);
        env->set_ambient_source(Environment::AMBIENT_SOURCE_SKY);
        changed.push_back("sky");
    };
    const std::string preset = to_std(to_godot(req.preset).to_lower());
    if (preset == "outdoor") {
        make_sky(Color(0.38, 0.45, 0.55), Color(0.65, 0.65, 0.67), Color(0.2, 0.17, 0.13), Color(0.65, 0.65, 0.67));
        env->set_tonemapper(Environment::TONE_MAPPER_FILMIC);
    } else if (preset == "indoor") {
        env->set_background(Environment::BG_COLOR);
        env->set_bg_color(Color(0.12, 0.12, 0.14));
        env->set_ambient_source(Environment::AMBIENT_SOURCE_COLOR);
        env->set_ambient_light_color(Color(0.35, 0.35, 0.4));
        env->set_ambient_light_energy(0.8);
        env->set_tonemapper(Environment::TONE_MAPPER_FILMIC);
        if (req.sky)
            make_sky(Color(0.2, 0.2, 0.22), Color(0.3, 0.3, 0.32), Color(0.1, 0.1, 0.1), Color(0.3, 0.3, 0.32));
    } else if (preset == "studio") {
        env->set_background(Environment::BG_COLOR);
        env->set_bg_color(Color(0.9, 0.9, 0.9));
        env->set_ambient_source(Environment::AMBIENT_SOURCE_COLOR);
        env->set_ambient_light_color(Color(1, 1, 1));
        env->set_ambient_light_energy(1.2);
        env->set_tonemapper(Environment::TONE_MAPPER_ACES);
        if (req.sky)
            make_sky(Color(0.85, 0.85, 0.85), Color(0.95, 0.95, 0.95), Color(0.8, 0.8, 0.8), Color(0.95, 0.95, 0.95));
    } else if (preset == "night") {
        make_sky(Color(0.02, 0.03, 0.08), Color(0.08, 0.09, 0.16), Color(0.01, 0.01, 0.02), Color(0.06, 0.06, 0.1));
        env->set_ambient_light_energy(0.3);
        env->set_tonemapper(Environment::TONE_MAPPER_FILMIC);
        env->set_glow_enabled(true);
        changed.push_back("glow_enabled");
    } else {
        fail("Unknown environment preset '" + req.preset + "'; use outdoor, indoor, studio, or night");
    }
    if (req.sky_properties && !req.sky_properties->empty()) {
        if (sky_mat.is_null())
            make_sky(Color(0.38, 0.45, 0.55), Color(0.65, 0.65, 0.67), Color(0.2, 0.17, 0.13), Color(0.65, 0.65, 0.67));
        const auto sky_changed = apply_properties(*req.sky_properties, sky_mat);
        for (const auto &k : sky_changed)
            changed.push_back("sky." + k);
    }
    if (req.properties && !req.properties->empty()) {
        const auto env_changed = apply_properties(*req.properties, env);
        for (const auto &k : env_changed)
            changed.push_back(k);
    }
    return finish_builder(target, env, "Create Environment", std::move(changed));
}

proto::ResourceMutationResult gradient_texture_create(const proto::GradientTextureRequest &req) {
    const BuilderTarget target = resolve_builder_target(req.path, req.slot, req.overwrite.value_or(false), false);
    if (req.stops.size() < 2)
        fail("Provide at least two gradient stops");
    std::vector<proto::GradientStop> stops = req.stops;
    std::stable_sort(stops.begin(), stops.end(), [](const auto &a, const auto &b) { return a.offset < b.offset; });
    PackedFloat32Array offsets;
    PackedColorArray colors;
    for (const auto &stop : stops) {
        offsets.push_back(static_cast<float>(stop.offset));
        colors.push_back(res::parse_color(stop.color));
    }
    Ref<Gradient> gradient;
    gradient.instantiate();
    gradient->set_offsets(offsets);
    gradient->set_colors(colors);
    Ref<GradientTexture2D> texture;
    texture.instantiate();
    texture->set_gradient(gradient);
    texture->set_width(static_cast<int32_t>(std::clamp<std::int64_t>(req.width, 1, INT32_MAX)));
    texture->set_height(static_cast<int32_t>(std::clamp<std::int64_t>(req.height, 1, INT32_MAX)));
    const std::string fill = to_std(to_godot(req.fill.value_or("linear")).to_lower());
    if (fill == "linear")
        texture->set_fill(GradientTexture2D::FILL_LINEAR);
    else if (fill == "radial")
        texture->set_fill(GradientTexture2D::FILL_RADIAL);
    else if (fill == "square")
        texture->set_fill(GradientTexture2D::FILL_SQUARE);
    else
        fail("Unknown fill '" + req.fill.value_or("") + "'; use linear, radial, or square");
    return finish_builder(target, texture, "Create Gradient Texture", {"gradient", "width", "height", "fill"});
}

proto::ResourceMutationResult noise_texture_create(const proto::NoiseTextureRequest &req) {
    const BuilderTarget target = resolve_builder_target(req.path, req.slot, req.overwrite.value_or(false), false);
    Ref<FastNoiseLite> noise;
    noise.instantiate();
    const std::string type = to_std(to_godot(req.noise_type.value_or("simplex_smooth")).to_lower().replace("-", "_"));
    if (type == "simplex")
        noise->set_noise_type(FastNoiseLite::TYPE_SIMPLEX);
    else if (type == "simplex_smooth")
        noise->set_noise_type(FastNoiseLite::TYPE_SIMPLEX_SMOOTH);
    else if (type == "cellular")
        noise->set_noise_type(FastNoiseLite::TYPE_CELLULAR);
    else if (type == "perlin")
        noise->set_noise_type(FastNoiseLite::TYPE_PERLIN);
    else if (type == "value_cubic")
        noise->set_noise_type(FastNoiseLite::TYPE_VALUE_CUBIC);
    else if (type == "value")
        noise->set_noise_type(FastNoiseLite::TYPE_VALUE);
    else
        fail("Unknown noise type; use simplex, simplex_smooth, cellular, perlin, value_cubic, or value");
    if (req.frequency)
        noise->set_frequency(static_cast<float>(*req.frequency));
    if (req.octaves)
        noise->set_fractal_octaves(static_cast<int32_t>(std::clamp<std::int64_t>(*req.octaves, INT32_MIN, INT32_MAX)));
    if (req.seed)
        noise->set_seed(static_cast<int32_t>(std::clamp<std::int64_t>(*req.seed, INT32_MIN, INT32_MAX)));
    Ref<NoiseTexture2D> texture;
    texture.instantiate();
    texture->set_noise(noise);
    texture->set_width(static_cast<int32_t>(std::clamp<std::int64_t>(req.width, 1, INT32_MAX)));
    texture->set_height(static_cast<int32_t>(std::clamp<std::int64_t>(req.height, 1, INT32_MAX)));
    texture->set_seamless(req.seamless);
    return finish_builder(target, texture, "Create Noise Texture", {"noise", "width", "height", "seamless"});
}

} // namespace

void register_resource_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::resourceInfo>(resource_info);
    d.on<proto::method::resourceSearch>(resource_search);
    d.on<proto::method::resourceLoad>(resource_load);
    d.on<proto::method::resourceInspect>(resource_inspect);
    d.on<proto::method::resourceSet>(resource_set);
    d.on<proto::method::resourceInline>(resource_inline);
    d.on<proto::method::resourceCreate>(resource_create);
    d.on<proto::method::resourceUpdate>(resource_update);
    d.on<proto::method::resourceDelete>(resource_delete);
    d.on<proto::method::curveSet>(curve_set);
    d.on<proto::method::environmentCreate>(environment_create);
    d.on<proto::method::gradientTextureCreate>(gradient_texture_create);
    d.on<proto::method::noiseTextureCreate>(noise_texture_create);
}

} // namespace xo
