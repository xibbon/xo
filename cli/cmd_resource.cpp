// resource verbs (port of CommandsXo/xoCmdResource.swift).
#include <iostream>
#include <map>
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

// ---------------------------------------------------------------------------
// Output

const std::vector<std::string> kSetFields = {"node_path", "property_name", "resource_path", "resource_type"};

std::string md(const std::string &s) {
    std::string out;
    for (char c : s)
        out += c == '|' ? std::string("\\|") : std::string(1, c);
    return out;
}

std::string joined(const json &values, const std::string &separator) {
    std::string out;
    if (!values.is_array())
        return out;
    for (const auto &v : values)
        out += (out.empty() ? "" : separator) + field_text(v);
    return out;
}

/// XogotResourceMutationResult.xoOutputFields.
void print_mutation(const json &result) {
    Fields fields = fields_of(result, {"path", "type"});
    fields.emplace_back("changed_properties", joined(result.value("changed_properties", json::array()), ", "));
    print_object(result, fields);
}

void print_set(const json &result) { print_object(result, fields_of(result, kSetFields)); }

/// Field/value rows, then a table of `rows` with `columns` (printResourceInfo
/// and printResourceLoad in the Swift CLI).
void print_head_and_table(const json &result, const Fields &head, const json &rows,
                          const std::vector<std::string> &columns) {
    const OutputFormat format = options().format();
    if (format == OutputFormat::Json) {
        print_json(result);
        return;
    }
    if (format == OutputFormat::Table) {
        for (const auto &f : head)
            std::cout << f.first << "\t" << f.second << "\n";
        if (!rows.is_array() || rows.empty())
            return;
        std::cout << "\n";
        for (std::size_t i = 0; i < columns.size(); ++i)
            std::cout << (i ? "\t" : "") << columns[i];
        std::cout << "\n";
        for (const auto &r : rows) {
            for (std::size_t i = 0; i < columns.size(); ++i)
                std::cout << (i ? "\t" : "") << field_text(r.value(columns[i], json(nullptr)));
            std::cout << "\n";
        }
        return;
    }
    std::cout << "| field | value |\n| --- | --- |\n";
    for (const auto &f : head)
        std::cout << "| " << f.first << " | " << md(f.second) << " |\n";
    if (!rows.is_array() || rows.empty())
        return;
    std::cout << "\n|";
    for (const auto &c : columns)
        std::cout << " " << c << " |";
    std::cout << "\n|";
    for (std::size_t i = 0; i < columns.size(); ++i)
        std::cout << " --- |";
    std::cout << "\n";
    for (const auto &r : rows) {
        std::cout << "|";
        for (const auto &c : columns)
            std::cout << " " << md(field_text(r.value(c, json(nullptr)))) << " |";
        std::cout << "\n";
    }
}

void print_info(const json &result) {
    Fields head = fields_of(result, {"type", "parent_class", "can_instantiate", "is_abstract", "property_count"});
    const json subclasses = result.value("concrete_subclasses", json::array());
    if (subclasses.is_array() && !subclasses.empty())
        head.emplace_back("concrete_subclasses",
                          joined(subclasses, options().format() == OutputFormat::Markdown ? ", " : ","));
    print_head_and_table(result, head, result.value("properties", json::array()),
                         {"name", "type", "class_name", "hint", "hint_string", "usage"});
}

void print_load(const json &result) {
    print_head_and_table(result, fields_of(result, {"path", "type"}), result.value("properties", json::array()),
                         {"name", "type", "value"});
}

// ---------------------------------------------------------------------------
// Argument helpers

std::string trimmed(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

/// parseResourceProperties: --properties-json first, then each NAME=VARIANT.
std::map<std::string, std::string> resource_properties(const std::vector<std::string> &assignments,
                                                       const std::optional<std::string> &properties_json) {
    std::map<std::string, std::string> properties;
    if (properties_json) {
        json parsed;
        try {
            parsed = json::parse(*properties_json);
        } catch (const json::exception &) {
            throw XoError("--properties-json must be a JSON object with string values", exit_code::Usage);
        }
        if (!parsed.is_object())
            throw XoError("--properties-json must be a JSON object with string values", exit_code::Usage);
        for (const auto &[key, value] : parsed.items()) {
            if (!value.is_string())
                throw XoError("--properties-json must be a JSON object with string values", exit_code::Usage);
            properties[key] = value.get<std::string>();
        }
    }
    for (const auto &assignment : assignments) {
        const auto equals = assignment.find('=');
        if (equals == std::string::npos)
            throw XoError("--property values must use NAME=VARIANT", exit_code::Usage);
        const std::string name = trimmed(assignment.substr(0, equals));
        const std::string value = trimmed(assignment.substr(equals + 1));
        if (name.empty())
            throw XoError("--property name may not be empty", exit_code::Usage);
        if (value.empty())
            throw XoError("--property value may not be empty", exit_code::Usage);
        properties[name] = value;
    }
    return properties;
}

/// parsePropertyAssignments (xoCmdWorkflows.swift): `--set NAME=VALUE` pairs.
std::map<std::string, std::string> set_assignments(const std::vector<std::string> &pairs) {
    std::map<std::string, std::string> out;
    for (const auto &pair : pairs) {
        const auto equals = pair.find('=');
        if (equals == std::string::npos)
            throw XoError("Property assignment '" + pair + "' must be NAME=VALUE", exit_code::Usage);
        const std::string name = trimmed(pair.substr(0, equals));
        if (name.empty())
            throw XoError("Property assignment '" + pair + "' has no name", exit_code::Usage);
        out[name] = pair.substr(equals + 1);
    }
    return out;
}

json parse_json_option(const std::string &text, const std::string &what) {
    try {
        return json::parse(text);
    } catch (const json::exception &e) {
        throw XoError("Invalid " + what + " JSON: " + e.what(), exit_code::Usage);
    }
}

// ---------------------------------------------------------------------------
// Verbs

void add_inspection(CLI::App *resource) {
    auto info = std::make_shared<proto::ResourceInfoRequest>();
    auto *cmd = resource->add_subcommand("info", "Show metadata for a resource type.");
    cmd->add_option("type_name", info->type_name, "Godot resource class name.")->required();
    cmd->callback([info] { print_info(call<proto::method::resourceInfo>(*info)); });

    auto search = std::make_shared<proto::ResourceSearchRequest>();
    cmd = resource->add_subcommand("search", "Search project resources.");
    cmd->add_option("--type", search->type, "Exact Godot resource type filter.");
    cmd->add_option("--path", search->path, "Case-insensitive path substring filter.");
    cmd->add_option("--base", search->base, "Base class filter; matches the class and its subclasses.");
    cmd->callback([search] {
        const json result = call<proto::method::resourceSearch>(*search);
        const json resources = result.value("resources", json::array());
        std::vector<Fields> rows;
        for (const auto &r : resources)
            rows.push_back(fields_of(r, {"path", "type"}));
        print_list(resources, rows);
    });

    auto load = std::make_shared<proto::ResourceLoadRequest>();
    cmd = resource->add_subcommand("load", "Load a saved resource file.");
    cmd->add_option("resource_path", load->path, "Godot resource path, such as res://foo/bar.tres.")->required();
    cmd->callback([load] { print_load(call<proto::method::resourceLoad>(*load)); });
}

void add_set_verbs(CLI::App *resource) {
    auto set = std::make_shared<proto::ResourceSetRequest>();
    auto *cmd = resource->add_subcommand("set", "Set a node resource property.");
    cmd->add_option("node_path", set->node_path, "Absolute node path in the active scene.")->required();
    cmd->add_option("property_name", set->property_name, "Property name on the node.")->required();
    cmd->add_option("resource_path", set->resource_path, "Resource path to assign.");
    cmd->add_flag("--clear", set->clear, "Clear the resource value instead of assigning one.");
    cmd->add_option("--new", set->new_type, "Instantiate a new Resource of the given Godot type.");
    cmd->callback([set] {
        const int provided = int(set->resource_path.has_value()) + int(set->clear) + int(set->new_type.has_value());
        if (provided != 1)
            throw XoError("Provide exactly one of RESOURCE_PATH, --clear, or --new TYPE", exit_code::Usage);
        print_set(call<proto::method::resourceSet>(*set));
    });

    struct InlineArgs {
        proto::ResourceInlineRequest req;
        std::vector<std::string> set;
    };
    auto in = std::make_shared<InlineArgs>();
    cmd = resource->add_subcommand(
        "inline", "Create a built-in (inline) resource on a node property and configure it in one step.");
    cmd->add_option("node", in->req.node_path, "Absolute node path.")->required();
    cmd->add_option("property", in->req.property_name, "Property that holds the resource, such as shape or "
                                                        "process_material.")
        ->required();
    cmd->add_option("--type", in->req.type, "Resource class to instantiate.")->required();
    cmd->add_option("--set", in->set, "Property assignments NAME=VALUE on the new resource.");
    cmd->callback([in] {
        in->req.properties = set_assignments(in->set);
        print_set(call<proto::method::resourceInline>(in->req));
    });
}

void add_file_verbs(CLI::App *resource) {
    struct CreateArgs {
        proto::ResourceCreateRequest req;
        std::vector<std::string> property;
        std::optional<std::string> properties_json;
    };
    auto cr = std::make_shared<CreateArgs>();
    auto *cmd = resource->add_subcommand("create", "Create and save a standalone .tres resource.");
    cmd->add_option("path", cr->req.path, "Godot resource path, such as res://materials/player.tres.")->required();
    cmd->add_option("--type", cr->req.type, "Godot resource class to instantiate.")->required();
    cmd->add_option("--property", cr->property, "Property assignment in NAME=VARIANT form. May be repeated.")
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);
    cmd->add_option("--properties-json", cr->properties_json,
                    "JSON object whose string values are Godot Variant expressions.");
    cmd->callback([cr] {
        cr->req.properties = resource_properties(cr->property, cr->properties_json);
        print_mutation(call<proto::method::resourceCreate>(cr->req));
    });

    auto up = std::make_shared<CreateArgs>();
    cmd = resource->add_subcommand("update", "Update properties on a saved resource.");
    cmd->add_option("path", up->req.path, "Godot resource path, such as res://materials/player.tres.")->required();
    cmd->add_option("--property", up->property, "Property assignment in NAME=VARIANT form. May be repeated.")
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);
    cmd->add_option("--properties-json", up->properties_json,
                    "JSON object whose string values are Godot Variant expressions.");
    cmd->callback([up] {
        if (up->property.empty() && !up->properties_json)
            throw XoError("Provide at least one --property or --properties-json", exit_code::Usage);
        proto::ResourceUpdateRequest req;
        req.path = up->req.path;
        req.properties = resource_properties(up->property, up->properties_json);
        print_mutation(call<proto::method::resourceUpdate>(req));
    });

    auto del = std::make_shared<proto::ResourceDeleteRequest>();
    cmd = resource->add_subcommand("delete", "Delete a saved resource file.");
    cmd->add_option("path", del->path, "Godot resource path, such as res://materials/player.tres.")->required();
    cmd->callback([del] { print_mutation(call<proto::method::resourceDelete>(*del)); });

    auto ins = std::make_shared<proto::ResourceInspectRequest>();
    ins->depth = 2;
    auto *inspect = resource->add_subcommand(
        "inspect", "Inspect a live resource graph on a node property or a saved resource file.");
    inspect->add_option("node", ins->node_path, "Absolute node path in the active scene (use with PROPERTY).");
    inspect->add_option("property", ins->property, "Node property holding the resource, such as shape or mesh.");
    inspect->add_option("--path", ins->resource_path, "Saved resource path (use instead of NODE and PROPERTY).");
    inspect->add_option("--depth", ins->depth, "Nested resource expansion depth (0..3).")->capture_default_str();
    inspect->callback([ins] {
        const bool uses_node = ins->node_path.has_value() || ins->property.has_value();
        const bool uses_path = ins->resource_path.has_value();
        if (uses_node == uses_path)
            throw XoError("Provide NODE and PROPERTY, or --path, not both", exit_code::Usage);
        if (uses_node && (!ins->node_path || !ins->property))
            throw XoError("Provide both NODE and PROPERTY", exit_code::Usage);
        if (ins->depth < 0 || ins->depth > 3)
            throw XoError("--depth must be 0 to 3", exit_code::Usage);
        const json result = call<proto::method::resourceInspect>(*ins);
        print_head_and_table(result, fields_of(result, {"node_path", "property", "resource_path", "depth", "root"}),
                             result.value("resources", json::array()), {"id", "type", "path", "reference_count", "omitted"});
    });
}

void add_builders(CLI::App *resource) {
    struct SlotArgs {
        std::optional<std::string> node;
        std::optional<std::string> property;
        void add(CLI::App *cmd) {
            cmd->add_option("--node", node, "Target node path (assigns inline as one undo action instead of a file).");
            cmd->add_option("--property", property, "Target node property (required with --node).");
        }
        std::optional<proto::ResourceSlot> resolve(const std::optional<std::string> &path) const {
            if (node.has_value() != property.has_value())
                throw XoError("Provide both --node and --property", exit_code::Usage);
            if (node.has_value() == path.has_value())
                throw XoError("Provide either a resource path or --node/--property, not both", exit_code::Usage);
            if (!node)
                return std::nullopt;
            return proto::ResourceSlot{*node, *property};
        }
    };

    struct CurveArgs {
        proto::CurveSetRequest req;
        SlotArgs slot;
        std::string points;
    };
    auto cv = std::make_shared<CurveArgs>();
    auto *cmd = resource->add_subcommand("curve", "Replace the points of a Curve, Curve2D, or Curve3D (created when "
                                                  "missing).");
    cmd->footer("Curve: [[x, y, leftTangent, rightTangent], ...]; Curve2D: [[x, y, inX, inY, outX, outY], ...]; "
                "Curve3D: [[x, y, z, in..., out...], ...].");
    cmd->add_option("path", cv->req.path, "Resource path (or omit and pass --node/--property).");
    cv->slot.add(cmd);
    cmd->add_option("--points", cv->points, "JSON array of points.")->required();
    cmd->add_option("--type", cv->req.type, "Curve, Curve2D, or Curve3D; required when the target holds no curve yet.");
    cmd->callback([cv] {
        cv->req.slot = cv->slot.resolve(cv->req.path);
        const json points = parse_json_option(cv->points, "points");
        bool ok = points.is_array();
        for (const auto &p : points) {
            if (!ok || !p.is_array())
                ok = false;
            else
                for (const auto &n : p)
                    ok = ok && n.is_number();
        }
        if (!ok)
            throw XoError("Invalid points JSON: expected an array of number arrays", exit_code::Usage);
        cv->req.points = points.get<std::vector<std::vector<double>>>();
        print_mutation(call<proto::method::curveSet>(cv->req));
    });

    struct EnvArgs {
        proto::EnvironmentCreateRequest req;
        SlotArgs slot;
        bool overwrite = false;
        std::vector<std::string> set_props;
        std::vector<std::string> sky_props;
    };
    auto env = std::make_shared<EnvArgs>();
    env->req.preset = "outdoor";
    cmd = resource->add_subcommand("environment", "Create an Environment (and optional Sky) from a preset.");
    cmd->add_option("path", env->req.path, "Resource path, such as res://env/outdoor.tres.");
    env->slot.add(cmd);
    cmd->add_option("--preset", env->req.preset, "outdoor, indoor, studio, or night.")->capture_default_str();
    cmd->add_flag("--sky", env->req.sky,
                  "Add a procedural sky to indoor/studio presets (outdoor and night always have one).");
    cmd->add_flag("--overwrite", env->overwrite, "Replace an existing resource file.");
    cmd->add_option("--set", env->set_props, "Environment property assignments KEY=VALUE.");
    cmd->add_option("--sky-set", env->sky_props, "ProceduralSkyMaterial property assignments KEY=VALUE.");
    cmd->callback([env] {
        env->req.slot = env->slot.resolve(env->req.path);
        if (env->overwrite)
            env->req.overwrite = true;
        if (!env->set_props.empty())
            env->req.properties = resource_properties(env->set_props, std::nullopt);
        if (!env->sky_props.empty())
            env->req.sky_properties = resource_properties(env->sky_props, std::nullopt);
        print_mutation(call<proto::method::environmentCreate>(env->req));
    });

    struct GradientArgs {
        proto::GradientTextureRequest req;
        SlotArgs slot;
        bool overwrite = false;
        std::string stops;
    };
    auto gr = std::make_shared<GradientArgs>();
    gr->req.width = 64;
    gr->req.height = 64;
    cmd = resource->add_subcommand("gradient-texture", "Create a GradientTexture2D from color stops.");
    cmd->add_option("path", gr->req.path, "Resource path, such as res://textures/sky.tres.");
    gr->slot.add(cmd);
    cmd->add_option("--stops", gr->stops,
                    "JSON stops: [{\"offset\": 0, \"color\": \"#ff0000\"}, {\"offset\": 1, \"color\": \"#0000ff\"}].")
        ->required();
    cmd->add_option("--width", gr->req.width, "Texture width.")->capture_default_str();
    cmd->add_option("--height", gr->req.height, "Texture height.")->capture_default_str();
    cmd->add_option("--fill", gr->req.fill, "linear, radial, or square.");
    cmd->add_flag("--overwrite", gr->overwrite, "Replace an existing resource file.");
    cmd->callback([gr] {
        gr->req.slot = gr->slot.resolve(gr->req.path);
        if (gr->overwrite)
            gr->req.overwrite = true;
        const json stops = parse_json_option(gr->stops, "stops");
        if (!stops.is_array())
            throw XoError("Invalid stops JSON: expected an array of {\"offset\", \"color\"} objects", exit_code::Usage);
        gr->req.stops.clear();
        for (const auto &s : stops) {
            if (!s.is_object() || !s.contains("offset") || !s["offset"].is_number() || !s.contains("color") ||
                !s["color"].is_string())
                throw XoError("Invalid stops JSON: each stop needs a number \"offset\" and a string \"color\"",
                              exit_code::Usage);
            gr->req.stops.push_back({s["offset"].get<double>(), s["color"].get<std::string>()});
        }
        print_mutation(call<proto::method::gradientTextureCreate>(gr->req));
    });

    struct NoiseArgs {
        proto::NoiseTextureRequest req;
        SlotArgs slot;
        bool overwrite = false;
    };
    auto nz = std::make_shared<NoiseArgs>();
    nz->req.width = 512;
    nz->req.height = 512;
    cmd = resource->add_subcommand("noise-texture", "Create a NoiseTexture2D backed by a configured FastNoiseLite.");
    cmd->add_option("path", nz->req.path, "Resource path, such as res://textures/noise.tres.");
    nz->slot.add(cmd);
    cmd->add_option("--noise-type", nz->req.noise_type, "simplex, simplex_smooth, cellular, perlin, value_cubic, or value.");
    cmd->add_option("--frequency", nz->req.frequency, "Noise frequency.");
    cmd->add_option("--octaves", nz->req.octaves, "Fractal octaves.");
    cmd->add_option("--seed", nz->req.seed, "Noise seed.");
    cmd->add_option("--width", nz->req.width, "Texture width.")->capture_default_str();
    cmd->add_option("--height", nz->req.height, "Texture height.")->capture_default_str();
    cmd->add_flag("--seamless", nz->req.seamless, "Generate a seamless texture.");
    cmd->add_flag("--overwrite", nz->overwrite, "Replace an existing resource file.");
    cmd->callback([nz] {
        nz->req.slot = nz->slot.resolve(nz->req.path);
        if (nz->overwrite)
            nz->req.overwrite = true;
        print_mutation(call<proto::method::noiseTextureCreate>(nz->req));
    });
}

} // namespace

void add_resource_commands(CLI::App &app) {
    auto *resource = app.add_subcommand("resource", "Resource-related commands.");
    resource->footer("Use this command for generic Godot resource inspection, search, loading, and resource property "
                     "assignment. For TileSet-specific atlas sources, tiles, alternatives, scenes, and proxies, use "
                     "`xo tileset`.");
    resource->require_subcommand(1);
    add_inspection(resource);
    add_set_verbs(resource);
    add_file_verbs(resource);
    add_builders(resource);
}

} // namespace xo::cli
