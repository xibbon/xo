// script verbs (port of CommandsXo/xoCmdScript.swift).
#include <fstream>
#include <memory>
#include <sstream>

#include "commands.hpp"
#include "context.hpp"
#include "paths.hpp"

namespace xo::cli {

namespace {

std::string join(const std::vector<std::string> &items, const std::string &separator) {
    std::string out;
    for (const auto &item : items)
        out += (out.empty() ? "" : separator) + item;
    return out;
}

/// "severity line:column message" per line (formatScriptDiagnostics).
std::string format_diagnostics(const json &diagnostics) {
    std::vector<std::string> lines;
    for (const auto &d : diagnostics)
        lines.push_back(d.value("severity", "") + " " + std::to_string(d.value("line", 0)) + ":" +
                        std::to_string(d.value("column", 0)) + " " + d.value("message", ""));
    return join(lines, "\n");
}

/// Table fields of scriptCreate and scriptPatch replies.
void print_write_result(const json &result, const char *count_key) {
    json f = result;
    f["check"] = result.value("check", "none");
    f["diagnostics"] = format_diagnostics(result.value("diagnostics", json::array()));
    print_object(result, fields_of(f, {"path", "resolved_path", count_key, "check", "diagnostics"}));
}

std::string arguments_text(const json &args) {
    std::vector<std::string> out;
    for (const auto &a : args)
        out.push_back(a.value("name", "") + ": " + a.value("type", ""));
    return join(out, ", ");
}

void add_create(CLI::App *script) {
    struct Args {
        std::string path, string, source;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = script->add_subcommand("create", "Create a script file.");
    cmd->add_option("path", a->path, "Godot path for the script, such as res://player/player.gd.")->required();
    auto *str = cmd->add_option("--string", a->string, "GDScript source. Empty creates a blank file.");
    cmd->add_option("--source", a->source, "Local file path whose contents should be used.")->excludes(str);
    cmd->callback([a] {
        proto::ScriptCreateRequest req;
        req.path = a->path;
        if (!a->source.empty()) {
            std::ifstream in(u8path(a->source), std::ios::binary);
            if (!in)
                throw XoError("cannot read " + a->source);
            std::ostringstream ss;
            ss << in.rdbuf();
            req.content = ss.str();
        } else {
            req.content = a->string;
        }
        print_write_result(call<proto::method::scriptCreate>(req), "byte_count");
    });
}

void add_patch(CLI::App *script) {
    struct Args {
        std::string path, old_text, new_text;
        bool replace_all = false;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = script->add_subcommand("patch", "Patch a script file.");
    cmd->add_option("script-path", a->path, "Godot path to the script.")->required();
    cmd->add_option("--old-text,--oldText", a->old_text, "Exact substring to find.")->required();
    cmd->add_option("--new-text,--newText", a->new_text, "Replacement text. Empty deletes.")->required();
    cmd->add_flag("--replace-all", a->replace_all, "Replace every occurrence instead of requiring uniqueness.");
    cmd->callback([a] {
        if (a->old_text.empty())
            throw XoError("--old-text may not be empty", exit_code::Usage);
        proto::ScriptPatchRequest req;
        req.path = a->path;
        req.old_text = a->old_text;
        req.new_text = a->new_text;
        req.replace_all = a->replace_all;
        print_write_result(call<proto::method::scriptPatch>(req), "replacements");
    });
}

void add_check(CLI::App *script) {
    auto path = std::make_shared<std::string>();
    auto *cmd = script->add_subcommand("check", "Validate a GDScript file and report its diagnostics.");
    cmd->add_option("path", *path, "Godot path to the script, such as res://player.gd.")->required();
    cmd->callback([path] {
        proto::ScriptCheckRequest req;
        req.path = *path;
        json result = call<proto::method::scriptCheck>(req);
        const json diagnostics = result.value("diagnostics", json::array());
        int errors = 0, warnings = 0;
        for (const auto &d : diagnostics) {
            errors += d.value("severity", "") == "error";
            warnings += d.value("severity", "") == "warning";
        }
        json f = result;
        f["errors"] = errors;
        f["warnings"] = warnings;
        f["functions"] = join(result.value("functions", std::vector<std::string>{}), ", ");
        f["diagnostics"] = format_diagnostics(diagnostics);
        print_object(result, fields_of(f, {"path", "check", "errors", "warnings", "functions", "diagnostics"}));
    });
}

void add_outline(CLI::App *script) {
    auto path = std::make_shared<std::string>();
    auto *cmd = script->add_subcommand(
        "outline", "Show a script's class_name, base, functions, signals, variables, and constants.");
    cmd->add_option("path", *path, "Godot path to the script, such as res://player.gd.")->required();
    cmd->callback([path] {
        proto::ScriptOutlineRequest req;
        req.path = *path;
        json result = call<proto::method::scriptOutline>(req);
        std::vector<std::string> methods, signals, properties, constants;
        for (const auto &m : result.value("methods", json::array()))
            methods.push_back(std::string(m.value("is_static", false) ? "static " : "") + m.value("name", "") + "(" +
                              arguments_text(m.value("args", json::array())) + ") -> " + m.value("return_type", ""));
        for (const auto &s : result.value("signals", json::array()))
            signals.push_back(s.value("name", "") + "(" + arguments_text(s.value("args", json::array())) + ")");
        for (const auto &p : result.value("properties", json::array()))
            properties.push_back(std::string(p.value("exported", false) ? "@export " : "") + p.value("name", "") +
                                 ": " + p.value("type", ""));
        for (const auto &c : result.value("constants", json::array()))
            constants.push_back(c.value("name", "") + " = " + c.value("value", ""));
        json f = result;
        f["methods"] = join(methods, "\n");
        f["signals"] = join(signals, "\n");
        f["properties"] = join(properties, "\n");
        f["constants"] = join(constants, "\n");
        print_object(result, fields_of(f, {"path", "class_name", "base_class", "base_script", "methods", "signals",
                                           "properties", "constants"}));
    });
}

void add_attach(CLI::App *script) {
    struct Args {
        std::string node, script;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = script->add_subcommand("attach", "Attach a script to a node in the active scene.");
    cmd->add_option("node-path", a->node, "Absolute node path in the active scene.")->required();
    cmd->add_option("script-path", a->script, "Script path, such as res://player/player.gd.")->required();
    cmd->callback([a] {
        proto::ScriptAttachRequest req;
        req.node_path = a->node;
        req.script_path = a->script;
        json result = call<proto::method::scriptAttach>(req);
        print_object(result, fields_of(result, {"node_path", "script_path"}));
    });
}

void add_detach(CLI::App *script) {
    auto node = std::make_shared<std::string>();
    auto *cmd = script->add_subcommand("detach", "Detach the script from a node in the active scene.");
    cmd->add_option("node-path", *node, "Absolute node path in the active scene.")->required();
    cmd->callback([node] {
        proto::ScriptDetachRequest req;
        req.node_path = *node;
        json result = call<proto::method::scriptDetach>(req);
        print_object(result, fields_of(result, {"node_path"}));
    });
}

} // namespace

void add_script_commands(CLI::App &app) {
    auto *script = app.add_subcommand("script", "Create, modify, attach or detach scripts from nodes.");
    script->require_subcommand(1);
    add_create(script);
    add_patch(script);
    add_attach(script);
    add_detach(script);
    add_check(script);
    add_outline(script);
}

} // namespace xo::cli
