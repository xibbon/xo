// shader and material visual-shader verbs (port of CommandsXo/xoCmdShader.swift
// and CommandsXo/xoCmdVisualShader.swift).
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

std::string read_local_text(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw XoError("Could not read file: " + path, exit_code::Usage);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::optional<std::string> shader_code_input(const std::optional<std::string> &code,
                                             const std::optional<std::string> &code_file) {
    if (code_file)
        return read_local_text(*code_file);
    return code;
}

std::string format_uniforms(const json &uniforms) {
    std::string out;
    if (!uniforms.is_array())
        return out;
    for (const auto &u : uniforms) {
        const std::string name = u.value("name", std::string());
        const std::string type = u.value("type", std::string());
        const std::string hint = u.value("hint_string", std::string());
        std::string line = name + ": " + type;
        if (!hint.empty())
            line += " (" + hint + ")";
        out += (out.empty() ? "" : "\n") + line;
    }
    return out;
}

std::string format_diagnostics(const json &diags) {
    std::string out;
    if (!diags.is_array())
        return out;
    for (const auto &d : diags) {
        const std::string sev = d.value("severity", std::string("error"));
        const std::int64_t line = d.value("line", std::int64_t(0));
        const std::string msg = d.value("message", std::string());
        std::string row = sev + " line " + std::to_string(line) + ": " + msg;
        out += (out.empty() ? "" : "\n") + row;
    }
    return out;
}

std::string join_strings(const json &arr, const std::string &sep) {
    std::string out;
    if (!arr.is_array())
        return out;
    for (const auto &v : arr)
        out += (out.empty() ? "" : sep) + field_text(v);
    return out;
}

void print_shader_write(const json &r) {
    Fields fields = fields_of(r, {"path", "resolved_path", "source_kind", "shader_type", "byte_count", "overwritten"});
    if (r.contains("replacements") && !r["replacements"].is_null())
        fields.emplace_back("replacements", field_text(r["replacements"]));
    fields.emplace_back("uniforms", format_uniforms(r.value("uniforms", json::array())));
    fields.emplace_back("diagnostics", format_diagnostics(r.value("diagnostics", json::array())));
    print_object(r, fields);
}

void print_shader_info(const json &r) {
    Fields fields = fields_of(r, {"path", "source_kind", "shader_type", "line_count", "byte_count"});
    fields.emplace_back("render_modes", join_strings(r.value("render_modes", json::array()), ", "));
    fields.emplace_back("includes", join_strings(r.value("includes", json::array()), "\n"));
    fields.emplace_back("uniforms", format_uniforms(r.value("uniforms", json::array())));
    fields.emplace_back("code", r.value("code", std::string()));
    print_object(r, fields);
}

void print_shader_validate(const json &r) {
    std::int64_t errors = 0, warnings = 0;
    const json diags = r.value("diagnostics", json::array());
    if (diags.is_array()) {
        for (const auto &d : diags) {
            const std::string sev = d.value("severity", std::string());
            if (sev == "error")
                ++errors;
            else if (sev == "warning")
                ++warnings;
        }
    }
    Fields fields = fields_of(r, {"valid", "source_kind", "shader_type", "path"});
    fields.emplace_back("errors", std::to_string(errors));
    fields.emplace_back("warnings", std::to_string(warnings));
    fields.emplace_back("uniforms", format_uniforms(r.value("uniforms", json::array())));
    fields.emplace_back("diagnostics", format_diagnostics(diags));
    print_object(r, fields);
}

void print_visual_shader_info(const json &r) {
    std::string graph;
    if (r.contains("stages") && r["stages"].is_array()) {
        for (const auto &st : r["stages"]) {
            graph += (graph.empty() ? "" : "\n") + std::string("[") + st.value("stage", std::string()) + "]";
            if (st.contains("nodes") && st["nodes"].is_array()) {
                for (const auto &n : st["nodes"]) {
                    std::string ins, outs;
                    if (n.contains("inputs") && n["inputs"].is_array()) {
                        for (const auto &p : n["inputs"]) {
                            ins += (ins.empty() ? "" : " ") + field_text(p["index"]) + ":" +
                                   p.value("name", std::string()) + "(" + p.value("type", std::string()) + ")";
                        }
                    }
                    if (n.contains("outputs") && n["outputs"].is_array()) {
                        for (const auto &p : n["outputs"]) {
                            outs += (outs.empty() ? "" : " ") + field_text(p["index"]) + ":" +
                                    p.value("name", std::string()) + "(" + p.value("type", std::string()) + ")";
                        }
                    }
                    graph += "\n  " + field_text(n["id"]) + " " + n.value("type", std::string()) + " in[" + ins +
                             "] out[" + outs + "]";
                }
            }
            if (st.contains("connections") && st["connections"].is_array()) {
                for (const auto &c : st["connections"]) {
                    graph += "\n  " + field_text(c["from_node"]) + ":" + field_text(c["from_port"]) + " -> " +
                             field_text(c["to_node"]) + ":" + field_text(c["to_port"]);
                }
            }
        }
    }

    std::string varyings;
    if (r.contains("varyings") && r["varyings"].is_array()) {
        for (const auto &v : r["varyings"]) {
            varyings += (varyings.empty() ? "" : "\n") + v.value("name", std::string()) + " " +
                        v.value("mode", std::string()) + " " + v.value("type", std::string());
        }
    }

    Fields fields = fields_of(r, {"path", "mode", "valid"});
    fields.emplace_back("graph", graph);
    fields.emplace_back("varyings", varyings);
    fields.emplace_back("diagnostics", format_diagnostics(r.value("diagnostics", json::array())));
    if (r.contains("aliases") && r["aliases"].is_object()) {
        std::string aliases;
        for (auto it = r["aliases"].begin(); it != r["aliases"].end(); ++it)
            aliases += (aliases.empty() ? "" : ", ") + it.key() + "=" + field_text(it.value());
        fields.emplace_back("aliases", aliases);
    }
    if (r.contains("applied") && !r["applied"].is_null())
        fields.emplace_back("applied", field_text(r["applied"]));
    if (r.contains("code") && r["code"].is_string())
        fields.emplace_back("code", r["code"].get<std::string>());
    print_object(r, fields);
}

} // namespace

void add_shader_commands(CLI::App &app) {
    auto *shader = app.add_subcommand("shader", "Create, read, validate and patch .gdshader and .gdshaderinc files.");
    shader->require_subcommand(1);

    // shader create
    {
        struct Args {
            std::string path;
            std::optional<std::string> code, code_file, type;
            bool overwrite = false;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = shader->add_subcommand("create", "Create a shader or shader include file.");
        cmd->add_option("path", a->path, "Godot path, such as res://shaders/water.gdshader.")->required();
        cmd->add_option("--code", a->code, "Shader source text.");
        cmd->add_option("--code-file", a->code_file, "Local file that contains the shader source.");
        cmd->add_option("--type", a->type,
                        "Template type when no code is given: spatial, canvas_item, particles, sky or fog.");
        cmd->add_flag("--overwrite", a->overwrite, "Replace an existing file.");
        cmd->callback([a] {
            if (a->code && a->code_file)
                throw XoError("Provide either --code or --code-file, not both", exit_code::Usage);
            proto::ShaderCreateRequest req;
            req.path = a->path;
            req.code = shader_code_input(a->code, a->code_file);
            req.shader_type = a->type;
            req.overwrite = a->overwrite;
            print_shader_write(call<proto::method::shaderCreate>(req));
        });
    }

    // shader get
    {
        auto path = std::make_shared<std::string>();
        auto *cmd =
            shader->add_subcommand("get", "Show a shader's code, type, uniforms, render modes and includes.");
        cmd->add_option("path", *path, "Godot path to the shader or shader include.")->required();
        cmd->callback([path] {
            proto::ShaderGetRequest req;
            req.path = *path;
            print_shader_info(call<proto::method::shaderGet>(req));
        });
    }

    // shader validate
    {
        struct Args {
            std::optional<std::string> path, code, code_file, kind, base_path;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = shader->add_subcommand("validate", "Check shader text or a shader file and report errors and warnings.");
        cmd->add_option("path", a->path, "Godot path to a shader file to check.");
        cmd->add_option("--code", a->code, "Shader source text to check.");
        cmd->add_option("--code-file", a->code_file, "Local file that contains the shader source to check.");
        cmd->add_option("--kind", a->kind, "shader or include. Defaults to the path extension, or shader.");
        cmd->add_option("--base-path", a->base_path, "Godot path that relative #include lines resolve against.");
        cmd->callback([a] {
            const int sources = (a->path ? 1 : 0) + (a->code ? 1 : 0) + (a->code_file ? 1 : 0);
            if (sources != 1)
                throw XoError("Provide exactly one of PATH, --code, or --code-file", exit_code::Usage);
            proto::ShaderValidateRequest req;
            req.path = a->path;
            req.code = shader_code_input(a->code, a->code_file);
            req.kind = a->kind;
            req.base_path = a->base_path;
            print_shader_validate(call<proto::method::shaderValidate>(req));
        });
    }

    // shader patch
    {
        auto req = std::make_shared<proto::ShaderPatchRequest>();
        auto *cmd = shader->add_subcommand("patch", "Replace exact text in a shader file, validate the result, then write it.");
        cmd->add_option("path", req->path, "Godot path to the shader or shader include.")->required();
        cmd->add_option("--old", req->old_text, "Exact text to find.")->required();
        cmd->add_option("--new", req->new_text, "Replacement text. Empty deletes the text.")->required();
        cmd->add_flag("--replace-all", req->replace_all,
                      "Replace every occurrence. Without it, the text must occur once.");
        cmd->callback([req] { print_shader_write(call<proto::method::shaderPatch>(*req)); });
    }
}

void add_visual_shader_subcommand(CLI::App *material) {
    auto *vs = material->add_subcommand("visual-shader", "Create, inspect and edit VisualShader graphs.");
    vs->require_subcommand(1);

    // material visual-shader create
    {
        auto req = std::make_shared<proto::VisualShaderCreateRequest>();
        req->mode = "spatial";
        auto *cmd = vs->add_subcommand("create", "Create an empty VisualShader resource.");
        cmd->add_option("path", req->path, "Godot path, such as res://shaders/water.tres.")->required();
        cmd->add_option("--mode", req->mode, "spatial, canvas_item, particles, sky or fog.")->capture_default_str();
        cmd->add_flag("--overwrite", req->overwrite, "Replace an existing file.");
        cmd->callback([req] { print_visual_shader_info(call<proto::method::visualShaderCreate>(*req)); });
    }

    // material visual-shader get
    {
        auto req = std::make_shared<proto::VisualShaderGetRequest>();
        auto *cmd = vs->add_subcommand("get", "Show a VisualShader's nodes, ports, connections and varyings.");
        cmd->add_option("path", req->path, "VisualShader resource path.")->required();
        cmd->add_option("--stage", req->stage,
                        "One stage: vertex, fragment, light, start, process, collide, start_custom, process_custom, "
                        "sky or fog.");
        cmd->add_flag("--code", req->include_code, "Include the generated shader code.");
        cmd->callback([req] { print_visual_shader_info(call<proto::method::visualShaderGet>(*req)); });
    }

    // material visual-shader node-types
    {
        auto req = std::make_shared<proto::VisualShaderNodeTypesRequest>();
        auto *cmd = vs->add_subcommand("node-types", "List the VisualShaderNode classes that add_node accepts.");
        cmd->add_option("--filter", req->filter, "Keep classes whose name contains this text, such as Texture or Vector.");
        cmd->callback([req] {
            json r = call<proto::method::visualShaderNodeTypes>(*req);
            const json types = r.value("types", json::array());
            print_object(r, {{"count", std::to_string(types.size())}, {"types", join_strings(types, "\n")}});
        });
    }

    // material visual-shader edit
    {
        struct Args {
            std::string path;
            std::optional<std::string> ops, ops_file;
            bool dry_run = false;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = vs->add_subcommand("edit", "Apply a list of graph operations to a VisualShader.");
        cmd->add_option("path", a->path, "VisualShader resource path.")->required();
        cmd->add_option("--ops", a->ops, "JSON array of operations.");
        cmd->add_option("--ops-file", a->ops_file, "Local file that contains the JSON array of operations.");
        cmd->add_flag("--dry-run", a->dry_run, "Apply and check the operations without a write.");
        cmd->callback([a] {
            if (a->ops.has_value() == a->ops_file.has_value())
                throw XoError("Provide exactly one of --ops or --ops-file", exit_code::Usage);
            const std::string text = a->ops_file ? read_local_text(*a->ops_file) : *a->ops;
            proto::VisualShaderEditRequest req;
            req.path = a->path;
            req.dry_run = a->dry_run;
            try {
                const json j = json::parse(text);
                if (!j.is_array())
                    throw std::runtime_error("expected a JSON array of operations");
                for (const auto &item : j)
                    req.operations.push_back(proto::decode<proto::VisualShaderOperation>(item));
            } catch (const std::exception &e) {
                throw XoError(std::string("Invalid operations JSON: ") + e.what(), exit_code::Usage);
            }
            print_visual_shader_info(call<proto::method::visualShaderEdit>(req));
        });
    }
}

} // namespace xo::cli
