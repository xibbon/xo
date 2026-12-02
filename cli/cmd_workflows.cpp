// ui, theme, material, particles, camera, audio and csg verbs (port of
// CommandsXo/xoCmdWorkflows.swift).
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

using Props = std::map<std::string, std::string>;

// ---------------------------------------------------------------------------
// Arguments

std::string trim_ws(const std::string &s, const char *chars = " \t") {
    const auto b = s.find_first_not_of(chars);
    if (b == std::string::npos)
        return "";
    const auto e = s.find_last_not_of(chars);
    return s.substr(b, e - b + 1);
}

/// NAME=VALUE pairs (parsePropertyAssignments). Values are Godot text literals.
Props parse_assignments(const std::vector<std::string> &pairs) {
    Props out;
    for (const auto &pair : pairs) {
        const auto eq = pair.find('=');
        if (eq == std::string::npos)
            throw XoError("Property assignment '" + pair + "' must be NAME=VALUE", exit_code::Usage);
        const std::string name = trim_ws(pair.substr(0, eq));
        if (name.empty())
            throw XoError("Property assignment '" + pair + "' has no name", exit_code::Usage);
        out[name] = pair.substr(eq + 1);
    }
    return out;
}

/// NAME=INT pairs; a value that is not an integer is an error (parseIntAssignments).
std::map<std::string, std::int64_t> parse_int_assignments(const std::vector<std::string> &pairs,
                                                          const std::string &label) {
    std::map<std::string, std::int64_t> out;
    for (const auto &[name, value] : parse_assignments(pairs)) {
        std::int64_t v = 0;
        const auto res = std::from_chars(value.data(), value.data() + value.size(), v);
        if (value.empty() || res.ec != std::errc() || res.ptr != value.data() + value.size())
            throw XoError(label + " value for '" + name + "' must be an integer, got '" + value + "'",
                          exit_code::Usage);
        out[name] = v;
    }
    return out;
}

/// Exactly `count` numbers in one token, separated by commas or spaces (parseNumberList).
std::vector<double> parse_number_list(const std::string &text, std::size_t count, const std::string &label) {
    std::vector<double> values;
    bool ok = true;
    std::string part;
    auto flush = [&] {
        if (part.empty())
            return;
        char *end = nullptr;
        const double v = std::strtod(part.c_str(), &end);
        if (end != part.c_str() + part.size() || !std::isfinite(v))
            ok = false;
        values.push_back(v);
        part.clear();
    };
    for (char c : text) {
        if (c == ',' || c == ' ')
            flush();
        else
            part += c;
    }
    flush();
    if (!ok || values.size() != count)
        throw XoError(label + " takes " + std::to_string(count) + " numbers, such as \"1,2" +
                          (count > 2 ? ",3" : "") + "\"",
                      exit_code::Usage);
    return values;
}

/// The inline JSON, or the contents of a local file (loadJSONArgument).
std::string load_json_argument(const std::optional<std::string> &inline_json, const std::optional<std::string> &file) {
    if (inline_json && !inline_json->empty())
        return *inline_json;
    if (file && !file->empty()) {
        std::ifstream in(std::filesystem::u8path(*file), std::ios::binary);
        if (!in)
            throw XoError("Could not read " + *file);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }
    throw XoError("Provide the JSON inline or with --file.", exit_code::Usage);
}

/// A number as Swift String(Double) writes it: "1.0", "0.5".
std::string swift_double(const json &v) {
    if (!v.is_number())
        return field_text(v);
    const double d = v.get<double>();
    std::string s = shortest_double(d);
    if (s.find_first_of(".eEn") == std::string::npos)
        s += ".0";
    return s;
}

std::string joined(const json &values, const std::string &separator, bool doubles = false) {
    std::string out;
    if (!values.is_array())
        return out;
    for (const auto &v : values)
        out += (out.empty() ? "" : separator) + (doubles ? swift_double(v) : field_text(v));
    return out;
}

// ---------------------------------------------------------------------------
// Output (the xoOutputFields of the Swift reply types)

Fields workflow_node_fields(const json &r) {
    return {{"path", field_text(r.value("path", json()))},
            {"type", field_text(r.value("type", json()))},
            {"properties", joined(r.value("properties", json::array()), ", ")},
            {"warnings", joined(r.value("warnings", json::array()), "; ")}};
}

Fields mutation_fields(const json &r) {
    return {{"path", field_text(r.value("path", json()))},
            {"type", field_text(r.value("type", json()))},
            {"changed_properties", joined(r.value("changed_properties", json::array()), ", ")}};
}

void print_workflow_node(const json &r) { print_object(r, workflow_node_fields(r)); }
void print_mutation(const json &r) { print_object(r, mutation_fields(r)); }
void print_resource_set(const json &r) {
    print_object(r, fields_of(r, {"node_path", "property_name", "resource_path", "resource_type"}));
}
void print_property_set(const json &r) { print_object(r, fields_of(r, {"node_path", "property_name", "value"})); }

std::string optional_double(const json &r, const char *key) {
    return r.contains(key) && !r[key].is_null() ? swift_double(r[key]) : "";
}

/// Prints a list of {name, type, value} rows.
void print_properties(const json &rows) {
    std::vector<Fields> out;
    for (const auto &p : rows)
        out.push_back(fields_of(p, {"name", "type", "value"}));
    print_list(rows, out);
}

// ---------------------------------------------------------------------------
// Shared options

/// --parent, --name and --set (WorkflowParentOptions).
struct ParentOptions {
    std::string parent = "/";
    std::optional<std::string> name;
    std::vector<std::string> set;

    void add(CLI::App *cmd) {
        cmd->add_option("--parent", parent, "Absolute parent node path in the active scene.")->capture_default_str();
        cmd->add_option("--name", name, "Name for the new node.");
        cmd->add_option("--set", set, "Extra property assignments NAME=VALUE (Godot Variant expressions).");
    }
};

std::string upper(std::string s) {
    for (auto &c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string lower(std::string s) {
    for (auto &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// ---------------------------------------------------------------------------
// ui

void add_ui(CLI::App &app) {
    auto *ui = app.add_subcommand("ui", "Control layout, text, declarative UI trees, and vector drawing.");
    ui->require_subcommand(1);

    auto an = std::make_shared<proto::UIAnchorRequest>();
    auto *anchor = ui->add_subcommand("anchor", "Apply a Control anchor preset.");
    anchor->add_option("node", an->node_path, "Absolute Control path.")->required();
    anchor->add_option("preset", an->preset,
                       "full_rect, center, top_left, top_wide, left_wide, bottom_wide, hcenter_wide, ... "
                       "(Control.LayoutPreset names).")
        ->required();
    anchor->add_option("--mode", an->resize_mode, "minsize, keep_width, keep_height, or keep_size.");
    anchor->add_option("--margin", an->margin, "Margin in pixels (negatives allowed).")->capture_default_str();
    anchor->callback([an] {
        json r = call<proto::method::uiAnchor>(*an);
        print_object(r, {{"node_path", field_text(r.value("node_path", json()))},
                         {"preset", field_text(r.value("preset", json()))},
                         {"anchors", joined(r.value("anchors", json::array()), ", ", true)},
                         {"offsets", joined(r.value("offsets", json::array()), ", ", true)}});
    });

    auto tx = std::make_shared<proto::UITextRequest>();
    auto *text = ui->add_subcommand("text", "Set the text of a Label, Button, LineEdit, RichTextLabel, ...");
    text->add_option("node", tx->node_path, "Absolute Control path.")->required();
    text->add_option("text", tx->text, "Plain text (no quoting needed).")->required();
    text->callback([tx] { print_property_set(call<proto::method::uiText>(*tx)); });

    struct BuildArgs {
        std::string parent = "/";
        std::optional<std::string> spec, file;
        bool dry_run = false;
    };
    auto b = std::make_shared<BuildArgs>();
    auto *build = ui->add_subcommand("build", "Create a nested Control tree from a JSON spec, validated first.");
    build->footer("Spec: {\"type\": \"VBoxContainer\", \"name\": \"Menu\", \"anchor\": \"center\", \"props\": "
                  "{\"custom_minimum_size\": \"Vector2(200, 0)\", \"columns\": 3}, \"children\": [{\"type\": "
                  "\"Button\", \"name\": \"Play\", \"text\": \"Play\"}, {\"type\": \"Label\", \"text\": \"v1.0\"}]}. "
                  "Property values are Godot Variant expressions, or bare JSON numbers and booleans.");
    build->add_option("--parent", b->parent, "Absolute parent node path.")->capture_default_str();
    build->add_option("--spec", b->spec, "Inline JSON spec.");
    build->add_option("--file", b->file, "Local JSON file with the spec.");
    build->add_flag("--dry-run", b->dry_run, "Validate the spec without creating nodes.");
    build->callback([b] {
        const std::string text = load_json_argument(b->spec, b->file);
        proto::UIBuildRequest req;
        req.parent_path = b->parent;
        req.dry_run = b->dry_run;
        std::function<void(json &, const std::string &)> normalize_ui_spec = [&](json &node, const std::string &path) {
            if (!node.is_object())
                throw std::runtime_error(path + ": expected a JSON object");
            if (node.contains("properties") && !node.contains("props")) {
                node["props"] = std::move(node["properties"]);
                node.erase("properties");
            }
            if (node.contains("props")) {
                json &props = node["props"];
                if (!props.is_object())
                    throw std::runtime_error(path + ".props: expected a JSON object");
                for (auto it = props.begin(); it != props.end(); ++it) {
                    const std::string ppath = path + ".props." + it.key();
                    if (it->is_string()) {
                        continue;
                    } else if (it->is_boolean()) {
                        *it = it->get<bool>() ? "true" : "false";
                    } else if (it->is_number_integer()) {
                        *it = std::to_string(it->get<std::int64_t>());
                    } else if (it->is_number_unsigned()) {
                        *it = std::to_string(it->get<std::uint64_t>());
                    } else if (it->is_number_float()) {
                        *it = swift_double(*it);
                    } else {
                        throw std::runtime_error(
                            ppath + ": Expected a string holding a Godot Variant expression such as "
                                    "\"Vector2(300, 0)\", or a number or bool.");
                    }
                }
            }
            if (node.contains("children")) {
                json &children = node["children"];
                if (!children.is_array())
                    throw std::runtime_error(path + ".children: expected a JSON array");
                for (std::size_t i = 0; i < children.size(); ++i)
                    normalize_ui_spec(children[i], path + ".children[" + std::to_string(i) + "]");
            }
        };
        try {
            json j = json::parse(text);
            normalize_ui_spec(j, "spec");
            req.spec = proto::decode<proto::UINodeSpec>(j);
        } catch (const std::exception &e) {
            throw XoError(std::string("Invalid spec JSON: ") + e.what(), exit_code::Usage);
        }
        json r = call<proto::method::uiBuild>(req);
        print_object(r, {{"dry_run", field_text(r.value("dry_run", json(false)))},
                         {"created", joined(r.value("created", json::array()), "\n")},
                         {"warnings", joined(r.value("warnings", json::array()), "\n")}});
    });

    struct DrawArgs {
        std::string node;
        std::optional<std::string> recipe, file;
    };
    auto dr = std::make_shared<DrawArgs>();
    auto *draw = ui->add_subcommand("draw", "Attach a declarative vector-drawing recipe to a Control or Node2D.");
    draw->footer("The recipe is a JSON array of ops, each with a color (#hex or [r,g,b,a]) and one of: "
                 "{\"line\": [[x1,y1],[x2,y2]], \"width\": 2}, {\"rect\": [x,y,w,h], \"filled\": false}, "
                 "{\"circle\": [x,y,r]}, {\"arc\": [x,y,r,startDeg,endDeg]}, {\"polyline\": [[..]]}, "
                 "{\"polygon\": [[..]]}, {\"string\": {\"text\": \"Hi\", \"at\": [x,y], \"size\": 16}}. A shared "
                 "script (res://xogot_draw_recipe.gd) is attached and the recipe stored in its recipe_json export.");
    draw->add_option("node", dr->node, "Absolute node path.")->required();
    draw->add_option("--recipe", dr->recipe, "Inline JSON recipe.");
    draw->add_option("--file", dr->file, "Local JSON file with the recipe.");
    draw->callback([dr] {
        proto::UIDrawRequest req;
        req.node_path = dr->node;
        req.recipe = load_json_argument(dr->recipe, dr->file);
        json r = call<proto::method::uiDraw>(req);
        print_object(r, fields_of(r, {"node_path", "script_path", "ops"}));
    });

    struct OverrideArgs {
        std::string node;
        std::vector<std::string> styleboxes, fonts, icons, colors, constants, font_sizes, clear;
    };
    auto ov = std::make_shared<OverrideArgs>();
    auto *ovr = ui->add_subcommand("override", "Set or clear per-Control theme overrides as one undo action.");
    ovr->add_option("control", ov->node, "Absolute Control path.")->required();
    ovr->add_option("--stylebox", ov->styleboxes, "StyleBox overrides NAME=res://...");
    ovr->add_option("--font", ov->fonts, "Font overrides NAME=res://...");
    ovr->add_option("--icon", ov->icons, "Icon overrides NAME=res://...");
    ovr->add_option("--color", ov->colors, "Color overrides NAME=#hex or r,g,b,a.");
    ovr->add_option("--constant", ov->constants, "Constant overrides NAME=INT.");
    ovr->add_option("--font-size", ov->font_sizes, "Font size overrides NAME=INT.");
    ovr->add_option("--clear", ov->clear, "Overrides to clear: GROUP/NAME (styles, fonts, icons, colors, constants, font_sizes).");
    ovr->callback([ov] {
        proto::UIOverrideRequest req;
        req.node_path = ov->node;
        req.styleboxes = parse_assignments(ov->styleboxes);
        req.fonts = parse_assignments(ov->fonts);
        req.icons = parse_assignments(ov->icons);
        req.colors = parse_assignments(ov->colors);
        req.constants = parse_int_assignments(ov->constants, "--constant");
        req.font_sizes = parse_int_assignments(ov->font_sizes, "--font-size");
        req.clear = ov->clear;
        json r = call<proto::method::uiOverride>(req);
        print_object(r, {{"node_path", field_text(r.value("node_path", json()))},
                         {"changed_properties", joined(r.value("changed_properties", json::array()), ", ")}});
    });
}

// ---------------------------------------------------------------------------
// theme

void add_theme(CLI::App &app) {
    auto *theme =
        app.add_subcommand("theme", "Theme resources: colors, constants, font sizes, fonts, icons, style boxes, and application to controls.");
    theme->require_subcommand(1);

    auto create_path = std::make_shared<std::string>();
    auto *create = theme->add_subcommand("create", "Create an empty Theme resource.");
    create->add_option("path", *create_path, "Godot path, such as res://ui/main.theme or .tres.")->required();
    create->callback([create_path] {
        proto::ResourceCreateRequest req;
        req.path = *create_path;
        req.type = "Theme";
        print_mutation(call<proto::method::resourceCreate>(req));
    });

    struct SetArgs {
        std::string path, theme_type;
        std::vector<std::string> colors, constants, font_sizes, fonts, icons;
    };
    auto s = std::make_shared<SetArgs>();
    auto *set = theme->add_subcommand("set", "Set theme colors, constants, font sizes, fonts, and icons for a control class.");
    set->add_option("path", s->path, "Theme resource path.")->required();
    set->add_option("--class", s->theme_type, "Control class the items belong to, such as Button or Label.")
        ->required();
    set->add_option("--color", s->colors, "Color items NAME=#hex, e.g. font_color=#ffffff.");
    set->add_option("--constant", s->constants, "Constant items NAME=INT, e.g. h_separation=8.");
    set->add_option("--font-size", s->font_sizes, "Font size items NAME=INT, e.g. font_size=18.");
    set->add_option("--font", s->fonts, "Font items NAME=res://path/to/font.tres.");
    set->add_option("--icon", s->icons, "Icon items NAME=res://path/to/icon.png.");
    set->callback([s] {
        proto::ThemeSetRequest req;
        req.path = s->path;
        req.theme_type = s->theme_type;
        req.colors = parse_assignments(s->colors);
        req.constants = parse_int_assignments(s->constants, "--constant");
        req.font_sizes = parse_int_assignments(s->font_sizes, "--font-size");
        if (!s->fonts.empty())
            req.fonts = parse_assignments(s->fonts);
        if (!s->icons.empty())
            req.icons = parse_assignments(s->icons);
        print_mutation(call<proto::method::themeSet>(req));
    });

    struct BoxArgs {
        proto::ThemeStyleBoxRequest req;
        std::vector<double> margins;
        std::vector<double> texture_margins;
        bool antialias = false, no_antialias = false;
        bool draw_center = false, no_draw_center = false;
    };
    auto bx = std::make_shared<BoxArgs>();
    auto *box = theme->add_subcommand("stylebox", "Build a StyleBoxFlat or StyleBoxTexture and assign it to a theme item.");
    box->add_option("path", bx->req.path, "Theme resource path.")->required();
    box->add_option("--class", bx->req.theme_type, "Control class, such as Button or PanelContainer.")->required();
    box->add_option("--item", bx->req.item, "Style item name: normal, hover, pressed, disabled, focus, panel, ...")
        ->required();
    box->add_option("--type", bx->req.box_type, "Box type: flat (default) or texture (nine-slice StyleBoxTexture).");
    box->add_option("--bg", bx->req.bg_color, "Background color (#hex or r,g,b,a).");
    box->add_option("--border", bx->req.border_width, "Border width in pixels (all sides).");
    box->add_option("--border-color", bx->req.border_color, "Border color.");
    box->add_option("--radius", bx->req.corner_radius, "Corner radius in pixels (all corners).");
    box->add_option("--margins", bx->margins, "Content margins: one value or left top right bottom.");
    box->add_option("--shadow", bx->req.shadow_size, "Shadow size in pixels.");
    box->add_option("--shadow-color", bx->req.shadow_color, "Shadow color.");
    auto *aa = box->add_flag("--antialias", bx->antialias, "Anti-aliasing.");
    box->add_flag("--no-antialias", bx->no_antialias, "No anti-aliasing.")->excludes(aa);
    box->add_option("--texture", bx->req.texture, "Texture2D resource path (for --type texture).");
    box->add_option("--texture-margins", bx->texture_margins, "Nine-slice texture margins: one value or left top right bottom.");
    box->add_option("--axis-stretch", bx->req.axis_stretch, "Axis stretch mode: stretch, tile, or tile_fit.");
    auto *dc = box->add_flag("--draw-center", bx->draw_center, "Draw center slice (for --type texture).");
    box->add_flag("--no-draw-center", bx->no_draw_center, "Do not draw center slice.")->excludes(dc);
    box->add_option("--modulate", bx->req.modulate_color, "Modulate color (#hex or r,g,b,a, for --type texture).");
    box->callback([bx] {
        proto::ThemeStyleBoxRequest req = bx->req;
        if (!bx->margins.empty())
            req.content_margins = bx->margins;
        if (!bx->texture_margins.empty())
            req.texture_margins = bx->texture_margins;
        if (bx->antialias || bx->no_antialias)
            req.antialias = bx->antialias;
        if (bx->draw_center || bx->no_draw_center)
            req.draw_center = bx->draw_center;
        print_mutation(call<proto::method::themeStyleBox>(req));
    });

    auto ap = std::make_shared<proto::ThemeApplyRequest>();
    auto *apply = theme->add_subcommand("apply", "Assign a theme to a Control subtree, or clear it.");
    apply->add_option("node", ap->node_path, "Absolute Control path.")->required();
    apply->add_option("theme", ap->theme_path, "Theme resource path. Omit with --clear.");
    apply->add_flag("--clear", ap->clear, "Remove the node's theme.");
    apply->callback([ap] {
        if (ap->theme_path.has_value() == ap->clear)
            throw XoError("Pass a theme path or --clear.", exit_code::Usage);
        print_resource_set(call<proto::method::themeApply>(*ap));
    });
}

// ---------------------------------------------------------------------------
// material

void add_material(CLI::App &app) {
    auto *material = app.add_subcommand("material", "Create, inspect, list, assign, and edit materials.");
    material->require_subcommand(1);

    struct CreateArgs {
        proto::MaterialCreateRequest req;
        std::vector<std::string> set, uniform;
    };
    auto c = std::make_shared<CreateArgs>();
    auto *create =
        material->add_subcommand("create", "Create a StandardMaterial3D, ORMMaterial3D, CanvasItemMaterial, or ShaderMaterial.");
    create->add_option("kind", c->req.kind, "standard, orm, canvas, or shader.")->required();
    create->add_option("path", c->req.path, "Godot path, such as res://materials/hero.tres.")->required();
    create->add_option("--shader", c->req.shader_path, "Shader resource for shader materials.");
    create->add_option("--preset", c->req.preset, "metal, glass, emissive, unlit, matte, or ceramic (standard/orm only).");
    create->add_option("--set", c->set, "Property assignments NAME=VALUE.");
    create->add_option("--uniform", c->uniform, "Shader uniform assignments NAME=VALUE.");
    create->callback([c] {
        proto::MaterialCreateRequest req = c->req;
        req.properties = parse_assignments(c->set);
        req.uniforms = parse_assignments(c->uniform);
        print_mutation(call<proto::method::materialCreate>(req));
    });

    auto info_path = std::make_shared<std::string>();
    auto *info = material->add_subcommand("info", "Show a material's type, properties, and shader uniforms.");
    info->add_option("path", *info_path, "Material resource path.")->required();
    info->callback([info_path] {
        proto::ResourceLoadRequest req;
        req.path = *info_path;
        json r = call<proto::method::materialInfo>(req);
        if (options().format() == OutputFormat::Json) {
            print_json(r);
            return;
        }
        json rows = r.value("properties", json::array());
        for (const auto &u : r.value("uniforms", json::array()))
            rows.push_back(u);
        print_properties(rows);
    });

    struct ListArgs {
        std::optional<std::string> path;
        std::int64_t limit = 200;
    };
    auto l = std::make_shared<ListArgs>();
    auto *list = material->add_subcommand("list", "List material resources in the project.");
    list->add_option("--path", l->path, "Case-insensitive path substring.");
    list->add_option("--limit", l->limit, "Maximum files.")->capture_default_str();
    list->callback([l] {
        proto::FileSearchRequest req;
        req.type = "Material";
        req.path = l->path;
        req.limit = l->limit;
        const json files = call<proto::method::fileSearch>(req).value("files", json::array());
        std::vector<Fields> rows;
        for (const auto &f : files)
            rows.push_back(fields_of(f, {"path", "type", "size"}));
        print_list(files, rows);
    });

    auto as = std::make_shared<proto::MaterialAssignRequest>();
    as->slot = "override";
    auto *assign = material->add_subcommand(
        "assign", "Assign a material to a node slot: override, surface:N, canvas, or particles.");
    assign->add_option("node", as->node_path, "Absolute node path.")->required();
    assign->add_option("material", as->material_path, "Material resource path. Omit with --clear.");
    assign->add_option("--slot", as->slot,
                       "override (GeometryInstance3D), surface:N (MeshInstance3D), canvas (CanvasItem), particles.")
        ->capture_default_str();
    assign->add_flag("--clear", as->clear, "Clear the slot.");
    assign->callback([as] {
        if (as->material_path.has_value() == as->clear)
            throw XoError("Pass a material path or --clear.", exit_code::Usage);
        print_resource_set(call<proto::method::materialAssign>(*as));
    });

    struct SetArgs {
        std::string path;
        std::vector<std::string> assignments;
    };
    auto s = std::make_shared<SetArgs>();
    auto *set = material->add_subcommand("set", "Change properties of a saved material.");
    set->add_option("path", s->path, "Material resource path.")->required();
    set->add_option("assignments", s->assignments, "Property assignments NAME=VALUE.")->required();
    set->callback([s] {
        proto::ResourceUpdateRequest req;
        req.path = s->path;
        req.properties = parse_assignments(s->assignments);
        print_mutation(call<proto::method::resourceUpdate>(req));
    });

    add_visual_shader_subcommand(material);
}

// ---------------------------------------------------------------------------
// particles

void add_particles(CLI::App &app) {
    auto *particles =
        app.add_subcommand("particles", "Particle emitters: create with presets, configure, draw passes, restart, inspect.");
    particles->require_subcommand(1);

    struct CreateArgs {
        ParentOptions target;
        std::string dim = "2d";
        bool cpu = false, one_shot = false;
        std::optional<std::string> preset;
        std::optional<std::int64_t> amount;
        std::optional<double> lifetime;
    };
    auto c = std::make_shared<CreateArgs>();
    auto *create = particles->add_subcommand("create", "Create a GPU (default) or CPU particle emitter, optionally from a preset.");
    c->target.add(create);
    create->add_option("--dim", c->dim, "2d or 3d.")->capture_default_str();
    create->add_flag("--cpu", c->cpu, "Create a CPUParticles node instead of GPUParticles.");
    create->add_option("--preset", c->preset, "fire, smoke, spark, magic, rain, explosion, or lightning.");
    create->add_option("--amount", c->amount, "Particle count.");
    create->add_option("--lifetime", c->lifetime, "Particle lifetime in seconds.");
    create->add_flag("--one-shot", c->one_shot, "Emit once.");
    create->callback([c] {
        proto::ParticlesCreateRequest req;
        req.parent_path = c->target.parent;
        req.name = c->target.name.value_or(std::string(c->cpu ? "CPUParticles" : "GPUParticles") + upper(c->dim));
        req.dimension = c->dim;
        req.cpu = c->cpu;
        req.preset = c->preset;
        req.amount = c->amount;
        req.lifetime = c->lifetime;
        req.one_shot = c->one_shot;
        req.properties = parse_assignments(c->target.set);
        print_workflow_node(call<proto::method::particlesCreate>(req));
    });

    struct ConfigureArgs {
        std::string node_path;
        std::vector<std::string> node, process;
    };
    auto cf = std::make_shared<ConfigureArgs>();
    auto *configure = particles->add_subcommand("configure", "Set emitter and process-material properties.");
    configure->footer("--node sets properties on the emitter (amount, lifetime, explosiveness, ...); --process on the "
                      "ParticleProcessMaterial (GPU) or the emitter (CPU): direction, spread, gravity, "
                      "initial_velocity_min/max, color, scale_min/max, turbulence_enabled, ...");
    configure->add_option("node_path", cf->node_path, "Absolute emitter path.")->required();
    configure->add_option("--node", cf->node, "Emitter property assignments NAME=VALUE.");
    configure->add_option("--process", cf->process, "Process property assignments NAME=VALUE.");
    configure->callback([cf] {
        proto::ParticlesConfigureRequest req;
        req.node_path = cf->node_path;
        req.node_properties = parse_assignments(cf->node);
        req.process_properties = parse_assignments(cf->process);
        print_workflow_node(call<proto::method::particlesConfigure>(req));
    });

    auto dp = std::make_shared<proto::ParticlesDrawPassRequest>();
    auto *draw_pass = particles->add_subcommand("draw-pass", "Assign (or clear) a 3D draw pass mesh.");
    draw_pass->add_option("node", dp->node_path, "Absolute GPUParticles3D path.")->required();
    draw_pass->add_option("index", dp->index, "Draw pass 1-4.")->required();
    draw_pass->add_option("mesh", dp->mesh_path, "Mesh resource path; omit to clear.");
    draw_pass->callback([dp] { print_resource_set(call<proto::method::particlesDrawPass>(*dp)); });

    auto rs = std::make_shared<proto::AnimatedSpriteNodeRequest>();
    auto *restart = particles->add_subcommand("restart", "Restart an emitter to preview it in the editor.");
    restart->add_option("node", rs->node_path, "Absolute emitter path.")->required();
    restart->callback([rs] { print_workflow_node(call<proto::method::particlesRestart>(*rs)); });

    auto in = std::make_shared<proto::AnimatedSpriteNodeRequest>();
    auto *info = particles->add_subcommand("info", "Show an emitter, its process material, and draw passes.");
    info->add_option("node", in->node_path, "Absolute emitter path.")->required();
    info->callback([in] {
        json r = call<proto::method::particlesInfo>(*in);
        if (options().format() == OutputFormat::Json) {
            print_json(r);
            return;
        }
        json rows = r.value("properties", json::array());
        for (auto p : r.value("process_properties", json::array())) {
            p["name"] = "process_material:" + p.value("name", "");
            rows.push_back(p);
        }
        print_properties(rows);
    });
}

// ---------------------------------------------------------------------------
// camera

void add_camera(CLI::App &app) {
    auto *camera = app.add_subcommand("camera", "Cameras: create with presets, configure, follow a target, make current, list.");
    camera->require_subcommand(1);

    struct CreateArgs {
        std::string dim;
        ParentOptions target;
        std::optional<std::string> preset;
        bool current = false;
    };
    auto c = std::make_shared<CreateArgs>();
    auto *create = camera->add_subcommand("create", "Create a Camera2D or Camera3D.");
    create->add_option("dim", c->dim, "2d or 3d.")->required();
    c->target.add(create);
    create->add_option("--preset", c->preset, "top-down, platformer, cinematic, or action.");
    create->add_flag("--current", c->current, "Make it the current camera.");
    create->callback([c] {
        proto::CameraCreateRequest req;
        req.parent_path = c->target.parent;
        req.name = c->target.name.value_or(lower(c->dim) == "3d" ? "Camera3D" : "Camera2D");
        req.dimension = c->dim;
        req.preset = c->preset;
        req.make_current = c->current;
        req.properties = parse_assignments(c->target.set);
        print_workflow_node(call<proto::method::cameraCreate>(req));
    });

    struct SetArgs {
        proto::CameraSetRequest req;
        std::optional<std::string> limits;
        std::vector<double> drag_h, drag_v;
        std::vector<std::string> set;
    };
    auto s = std::make_shared<SetArgs>();
    auto *set = camera->add_subcommand(
        "set", "Configure limits, smoothing, drag margins (2D) or fov, near, far, projection (3D).");
    set->add_option("node", s->req.node_path, "Absolute camera path.")->required();
    set->add_option("--limits", s->limits, "Camera2D limits as one token: left,top,right,bottom (negatives allowed).");
    set->add_option("--smoothing", s->req.smoothing, "Camera2D position smoothing speed (0 disables).");
    set->add_option("--drag-h", s->drag_h, "Camera2D horizontal drag margins: left right (0-1).");
    set->add_option("--drag-v", s->drag_v, "Camera2D vertical drag margins: top bottom (0-1).");
    set->add_option("--fov", s->req.fov, "Camera3D field of view in degrees.");
    set->add_option("--near", s->req.near, "Camera3D near plane.");
    set->add_option("--far", s->req.far, "Camera3D far plane.");
    set->add_option("--projection", s->req.projection, "Camera3D projection: perspective, orthogonal, or frustum.");
    set->add_option("--set", s->set, "Extra property assignments NAME=VALUE.");
    set->callback([s] {
        proto::CameraSetRequest req = s->req;
        if (s->limits)
            req.limits = parse_number_list(*s->limits, 4, "--limits");
        if (!s->drag_h.empty())
            req.drag_horizontal = s->drag_h;
        if (!s->drag_v.empty())
            req.drag_vertical = s->drag_v;
        req.properties = parse_assignments(s->set);
        print_workflow_node(call<proto::method::cameraSet>(req));
    });

    auto f = std::make_shared<proto::CameraFollowRequest>();
    auto *follow = camera->add_subcommand("follow", "Reparent a camera under a target node so it follows it.");
    follow->add_option("node", f->node_path, "Absolute camera path.")->required();
    follow->add_option("target", f->target_path, "Absolute target node path.")->required();
    follow->add_option("--smoothing", f->smoothing, "Camera2D position smoothing speed.");
    follow->callback([f] { print_workflow_node(call<proto::method::cameraFollow>(*f)); });

    auto cu = std::make_shared<proto::AnimatedSpriteNodeRequest>();
    auto *current = camera->add_subcommand("current", "Make a camera the current one.");
    current->add_option("node", cu->node_path, "Absolute camera path.")->required();
    current->callback([cu] { print_workflow_node(call<proto::method::cameraCurrent>(*cu)); });

    camera->add_subcommand("list", "List cameras in the edited scene.")->callback([] {
        const json cameras = call<proto::method::cameraList>(proto::Empty{}).value("cameras", json::array());
        std::vector<Fields> rows;
        for (const auto &c : cameras)
            rows.push_back(fields_of(c, {"path", "type", "current"}));
        print_list(cameras, rows);
    });
}

// ---------------------------------------------------------------------------
// audio

void add_audio(CLI::App &app) {
    auto *audio = app.add_subcommand("audio", "Audio players, editor preview playback, and the project's audio streams.");
    audio->require_subcommand(1);

    struct CreateArgs {
        std::string dim = "1d";
        ParentOptions target;
        std::optional<std::string> stream, bus;
        std::optional<double> volume, pitch;
        bool autoplay = false;
    };
    auto c = std::make_shared<CreateArgs>();
    auto *create =
        audio->add_subcommand("create", "Create an AudioStreamPlayer (1d), AudioStreamPlayer2D, or AudioStreamPlayer3D.");
    create->add_option("dim", c->dim, "1d, 2d, or 3d.")->capture_default_str();
    c->target.add(create);
    create->add_option("--stream", c->stream, "Audio stream resource path.");
    create->add_option("--volume", c->volume, "Volume in dB (negative values allowed).");
    create->add_option("--pitch", c->pitch, "Pitch scale.");
    create->add_flag("--autoplay", c->autoplay, "Play automatically.");
    create->add_option("--bus", c->bus, "Audio bus name.");
    create->callback([c] {
        proto::AudioCreateRequest req;
        req.parent_path = c->target.parent;
        req.name = c->target.name.value_or("AudioStreamPlayer" + (lower(c->dim) == "1d" ? std::string() : upper(c->dim)));
        req.dimension = c->dim;
        req.stream_path = c->stream;
        req.volume_db = c->volume;
        req.pitch_scale = c->pitch;
        req.autoplay = c->autoplay;
        req.bus = c->bus;
        req.properties = parse_assignments(c->target.set);
        json r = call<proto::method::audioCreate>(req);
        Fields fields = workflow_node_fields(r.value("node", json::object()));
        fields.emplace_back("stream_path", field_text(r.value("stream_path", json())));
        fields.emplace_back("length", optional_double(r, "length"));
        print_object(r, fields);
    });

    struct SetArgs {
        std::string node;
        std::vector<std::string> assignments;
    };
    auto s = std::make_shared<SetArgs>();
    auto *set = audio->add_subcommand(
        "set", "Set player properties (volume_db, pitch_scale, autoplay, bus, stream via `resource set`).");
    set->add_option("node", s->node, "Absolute player path.")->required();
    set->add_option("assignments", s->assignments, "Property assignments NAME=VALUE.")->required();
    set->callback([s] {
        for (const auto &[name, value] : parse_assignments(s->assignments)) {
            proto::NodeSetPropertyRequest req;
            req.path = s->node;
            req.property_name = name;
            req.value = value;
            print_property_set(call<proto::method::nodeSetProperty>(req));
        }
    });

    auto print_preview = [](const json &r) {
        print_object(r, {{"playing", field_text(r.value("playing", json(false)))},
                         {"stream_path", field_text(r.value("stream_path", json()))},
                         {"length", optional_double(r, "length")}});
    };
    auto *preview = audio->add_subcommand("preview", "Play or stop an audio stream in the editor.");
    preview->require_subcommand(1);
    auto target = std::make_shared<std::string>();
    auto *play = preview->add_subcommand("play", "Play a stream (res:// path) or a player node's stream.");
    play->add_option("target", *target, "Stream resource path or absolute player node path.")->required();
    play->callback([target, print_preview] {
        const bool is_path = target->rfind("res://", 0) == 0 || target->rfind("user://", 0) == 0;
        proto::AudioPreviewRequest req;
        if (is_path)
            req.stream_path = *target;
        else
            req.node_path = *target;
        req.action = "play";
        print_preview(call<proto::method::audioPreview>(req));
    });
    preview->add_subcommand("stop", "Stop the editor preview.")->callback([print_preview] {
        proto::AudioPreviewRequest req;
        req.action = "stop";
        print_preview(call<proto::method::audioPreview>(req));
    });

    struct ListArgs {
        std::optional<std::string> path;
        std::int64_t limit = 200;
    };
    auto l = std::make_shared<ListArgs>();
    auto *list = audio->add_subcommand("list", "List the project's audio streams with their durations.");
    list->add_option("--path", l->path, "Case-insensitive path substring.");
    list->add_option("--limit", l->limit, "Maximum files.")->capture_default_str();
    list->callback([l] {
        proto::FileSearchRequest req;
        req.path = l->path;
        req.limit = l->limit;
        const json streams = call<proto::method::audioList>(req).value("streams", json::array());
        std::vector<Fields> rows;
        for (const auto &e : streams)
            rows.push_back({{"path", field_text(e.value("path", json()))},
                            {"type", field_text(e.value("type", json()))},
                            {"length", optional_double(e, "length")}});
        print_list(streams, rows);
    });
}

// ---------------------------------------------------------------------------
// csg

void add_csg(CLI::App &app) {
    auto *csg = app.add_subcommand("csg", "CSG shapes with union, intersection, or subtraction operations.");
    csg->require_subcommand(1);

    struct CreateArgs {
        std::string shape;
        ParentOptions target;
        std::optional<std::string> op, size;
        std::optional<double> radius, height;
    };
    auto c = std::make_shared<CreateArgs>();
    auto *create = csg->add_subcommand("create", "Create a CSG box, sphere, cylinder, torus, polygon, or mesh node.");
    create->add_option("shape", c->shape, "box, sphere, cylinder, torus, polygon, or mesh.")->required();
    c->target.add(create);
    create->add_option("--op", c->op, "union, intersection, or subtraction.");
    create->add_option("--size", c->size, "Box size, e.g. 'Vector3(2, 1, 1)'.");
    create->add_option("--radius", c->radius, "Sphere or cylinder radius.");
    create->add_option("--height", c->height, "Cylinder height.");
    create->callback([c] {
        proto::CSGCreateRequest req;
        req.parent_path = c->target.parent;
        req.name = c->target.name;
        req.shape = c->shape;
        req.operation = c->op;
        Props props = parse_assignments(c->target.set);
        if (c->size)
            props["size"] = *c->size;
        if (c->radius)
            props["radius"] = swift_double(json(*c->radius));
        if (c->height)
            props["height"] = swift_double(json(*c->height));
        req.properties = props;
        print_workflow_node(call<proto::method::csgCreate>(req));
    });

    auto op = std::make_shared<proto::CSGOperationRequest>();
    auto *set_op = csg->add_subcommand("op", "Set a CSG shape's boolean operation.");
    set_op->add_option("node", op->node_path, "Absolute CSG node path.")->required();
    set_op->add_option("operation", op->operation, "union, intersection, or subtraction.")->required();
    set_op->callback([op] { print_workflow_node(call<proto::method::csgOperation>(*op)); });
}

} // namespace

void add_workflow_commands(CLI::App &app) {
    add_ui(app);
    add_theme(app);
    add_material(app);
    add_particles(app);
    add_camera(app);
    add_audio(app);
    add_csg(app);
}

} // namespace xo::cli
