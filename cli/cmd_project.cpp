// project verbs (port of CommandsXo/xoCmdProject.swift).
//
// Phase 2 has `project run`, `project stop` and `project destination list`.
// Phase 3 adds setting, autoload, shader-global, types and class.
#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

Fields destination_fields(const json &d) {
    return fields_of(d, {"id", "name", "kind", "selected", "available", "detail"});
}

Fields run_fields(const json &r) {
    const json destination = r.value("destination", json::object());
    return {
        {"scene_path", field_text(r.value("scene_path", json(nullptr)))},
        {"destination_id", field_text(destination.value("id", json(nullptr)))},
        {"destination_name", field_text(destination.value("name", json(nullptr)))},
        {"destination_kind", field_text(destination.value("kind", json(nullptr)))},
        {"is_playing", field_text(r.value("is_playing", json(nullptr)))},
    };
}

/// Polls gameStatus until the game is live (waitUntilGameIsLive in
/// xoCmdProject.swift). It uses the same limits and error texts.
void wait_until_game_is_live() {
    using clock = std::chrono::steady_clock;
    constexpr auto wait_timeout = std::chrono::seconds(60);
    constexpr auto poll_interval = std::chrono::milliseconds(500);
    constexpr auto stopped_grace_period = std::chrono::seconds(5);
    constexpr int status_timeout_ms = 1000;

    const auto start = clock::now();
    const auto deadline = start + wait_timeout;
    const auto grace_deadline = start + stopped_grace_period;
    std::optional<std::string> last_state;
    std::optional<std::string> last_message;
    bool saw_launch = false;

    RpcClient client;
    connect_instance(client);
    while (clock::now() < deadline) {
        proto::GameTargetRequest req;
        req.timeout_ms = status_timeout_ms;
        const json status = client.call(proto::method::gameStatus::name, json(req),
                                        std::max(options().timeout_ms, status_timeout_ms + 5000));
        const std::string state = status.value("state", "");
        if (state == "live")
            return;
        if (state == "at-break")
            throw XoError("game stopped at a breakpoint or script error during startup; run `xo debug errors` for "
                          "details");
        // Right after the run request the launch can be not visible yet. Thus "stopped" counts
        // only after the game was seen launching, or after a short grace period.
        if (state == "stopped") {
            if (saw_launch || clock::now() >= grace_deadline)
                throw XoError("game exited before it became live; run `xo debug errors` for details");
        } else {
            saw_launch = true;
        }
        last_state = state;
        if (status.contains("message") && status["message"].is_string())
            last_message = status["message"].get<std::string>();
        else
            last_message.reset();
        std::this_thread::sleep_for(poll_interval);
    }

    std::string detail = "game did not become live within 60 seconds";
    if (last_state)
        detail += "; last state: " + *last_state;
    if (last_message && !last_message->empty())
        detail += "; " + *last_message;
    throw XoError(detail);
}

void add_run_command(CLI::App *project) {
    struct RunArgs {
        std::optional<std::string> scene;
        std::optional<std::string> destination;
        bool no_save = false;
        bool wait = false;
    };
    auto a = std::make_shared<RunArgs>();
    auto *run = project->add_subcommand("run", "Run the project.");
    run->add_option("--scene", a->scene, "Scene path to run. Defaults to the project main scene.");
    run->add_option("--destination", a->destination, "Destination identifier from `xo project destination list`.");
    run->add_flag("--no-save", a->no_save,
                  "Run without saving unsaved scene or script edits first (tests the on-disk state).");
    run->add_flag("--wait", a->wait, "Wait until the game is live.");
    run->callback([a] {
        proto::ProjectRunRequest req;
        req.scene = a->scene;
        req.destination = a->destination;
        req.no_save = a->no_save;
        const json result = call<proto::method::projectRun>(req);
        if (a->wait)
            wait_until_game_is_live();
        print_object(result, run_fields(result));
    });
}

// ---------------------------------------------------------------------------
// Phase 3: setting, autoload, shader-global, types, class

Fields setting_fields(const json &r) { return fields_of(r, {"key", "value"}); }
Fields autoload_fields(const json &r) { return fields_of(r, {"name", "path", "global"}); }
Fields shader_global_fields(const json &r) { return fields_of(r, {"name", "type", "value"}); }
Fields type_fields(const json &r) {
    return fields_of(r, {"type", "parent_class", "kind", "can_instantiate", "is_abstract", "path", "docs"});
}

std::string str(const json &o, const char *key) {
    return o.is_object() && o.contains(key) && o[key].is_string() ? o[key].get<std::string>() : std::string();
}

/// "name: Type = default, ..." (args() in the Swift xoOutputFields).
std::string args_text(const json &args) {
    std::string out;
    for (const auto &a : args) {
        if (!out.empty())
            out += ", ";
        out += str(a, "name") + ": " + str(a, "type");
        if (a.contains("default_value") && a["default_value"].is_string())
            out += " = " + a["default_value"].get<std::string>();
    }
    return out;
}

/// The member lines of `project class` (XogotClassInfoResult.xoOutputFields).
Fields class_fields(const json &r) {
    const std::string name = str(r, "name");
    auto declared = [&](const json &m) {
        const std::string in = str(m, "declared_in");
        return in == name ? std::string() : "  [" + in + "]";
    };
    auto lines = [&](const char *key, const std::function<std::string(const json &)> &line) {
        std::string out;
        for (const auto &m : r.value(key, json::array()))
            out += (out.empty() ? "" : "\n") + line(m);
        return out;
    };
    auto joined = [&](const char *key, const std::string &separator) {
        std::string out;
        for (const auto &v : r.value(key, json::array()))
            out += (out.empty() ? "" : separator) + (v.is_string() ? v.get<std::string>() : v.dump());
        return out;
    };
    Fields f = fields_of(r, {"name", "kind", "parent_class"});
    f.emplace_back("ancestors", joined("ancestors", " > "));
    for (const auto &kv : fields_of(r, {"can_instantiate", "is_abstract", "path", "brief_description"}))
        f.push_back(kv);
    f.emplace_back("properties", lines("properties", [&](const json &p) {
        std::string s = str(p, "name") + ": " + str(p, "type");
        if (p.contains("default_value") && p["default_value"].is_string())
            s += " = " + p["default_value"].get<std::string>();
        return s + declared(p);
    }));
    f.emplace_back("methods", lines("methods", [&](const json &m) {
        std::string qualifiers;
        for (const auto &q : m.value("qualifiers", json::array()))
            qualifiers += " " + q.get<std::string>();
        return str(m, "name") + "(" + args_text(m.value("args", json::array())) + ") -> " + str(m, "return_type") +
               qualifiers + declared(m);
    }));
    f.emplace_back("signals", lines("signals", [&](const json &s) {
        return str(s, "name") + "(" + args_text(s.value("args", json::array())) + ")" + declared(s);
    }));
    f.emplace_back("enums", lines("enums", [&](const json &e) {
        std::string values;
        for (const auto &v : e.value("values", json::array()))
            values += (values.empty() ? "" : ", ") + str(v, "name") + " = " + str(v, "value");
        return str(e, "name") + " { " + values + " }";
    }));
    f.emplace_back("constants", lines("constants", [&](const json &c) { return str(c, "name") + " = " + str(c, "value"); }));
    f.emplace_back("inheritors", joined("inheritors", ", "));
    return f;
}

void print_rows(const json &values, Fields (*fields)(const json &)) {
    std::vector<Fields> rows;
    for (const auto &v : values)
        rows.push_back(fields(v));
    print_list(values, rows);
}

void add_setting_commands(CLI::App *project) {
    auto *setting = project->add_subcommand("setting", "Project settings.");
    setting->alias("settings");
    setting->require_subcommand(1);

    auto key = std::make_shared<std::string>();
    auto *get = setting->add_subcommand("get", "Get a project setting.");
    get->add_option("key", *key, "Project setting key, such as application/run/main_scene.")->required();
    get->callback([key] {
        proto::ProjectSettingGetRequest req;
        req.key = *key;
        const json r = call<proto::method::projectSettingGet>(req);
        print_object(r, setting_fields(r));
    });

    auto set_args = std::make_shared<std::pair<std::string, std::string>>();
    auto *set = setting->add_subcommand("set", "Set a project setting. This saves project.godot.");
    set->add_option("key", set_args->first, "Project setting key, such as application/run/main_scene.")->required();
    set->add_option("value", set_args->second, "Godot Variant encoded as a string.")->required();
    set->callback([set_args] {
        proto::ProjectSettingSetRequest req;
        req.key = set_args->first;
        req.value = set_args->second;
        const json r = call<proto::method::projectSettingSet>(req);
        print_object(r, setting_fields(r));
    });
}

void add_autoload_commands(CLI::App *project) {
    auto *autoload = project->add_subcommand("autoload", "Project autoload singletons.");
    autoload->require_subcommand(1);

    autoload->add_subcommand("list", "List project autoloads.")->callback([] {
        const json r = call<proto::method::projectAutoloadList>({});
        print_rows(r.value("autoloads", json::array()), autoload_fields);
    });

    struct AddArgs {
        std::string name;
        std::string path;
        bool global = true;
    };
    auto a = std::make_shared<AddArgs>();
    auto *add = autoload->add_subcommand("add", "Add a project autoload. This saves project.godot.");
    add->add_option("name", a->name, "Autoload name.")->required();
    add->add_option("path", a->path, "Script path, such as res://autoloads/game.gd.")->required();
    add->add_flag("--global,!--no-global", a->global,
                  "Expose the autoload as a global singleton (default: --global).");
    add->callback([a] {
        proto::ProjectAutoloadAddRequest req;
        req.name = a->name;
        req.path = a->path;
        req.global = a->global;
        const json r = call<proto::method::projectAutoloadAdd>(req);
        print_object(r, autoload_fields(r));
    });

    auto name = std::make_shared<std::string>();
    auto *remove = autoload->add_subcommand("remove", "Remove a project autoload. This saves project.godot.");
    remove->add_option("name", *name, "Autoload name.")->required();
    remove->callback([name] {
        proto::ProjectAutoloadRemoveRequest req;
        req.name = *name;
        const json r = call<proto::method::projectAutoloadRemove>(req);
        print_object(r, autoload_fields(r));
    });
}

void add_shader_global_commands(CLI::App *project) {
    auto *sg = project->add_subcommand("shader-global", "Project shader globals.");
    sg->alias("shader-globals");
    sg->require_subcommand(1);

    sg->add_subcommand("list", "List project shader globals.")->callback([] {
        const json r = call<proto::method::projectShaderGlobalList>({});
        print_rows(r.value("globals", json::array()), shader_global_fields);
    });

    auto get_name = std::make_shared<std::string>();
    auto *get = sg->add_subcommand("get", "Get a project shader global.");
    get->add_option("name", *get_name, "Shader global name.")->required();
    get->callback([get_name] {
        proto::ProjectShaderGlobalGetRequest req;
        req.name = *get_name;
        const json r = call<proto::method::projectShaderGlobalGet>(req);
        print_object(r, shader_global_fields(r));
    });

    struct AddArgs {
        std::string name;
        std::string type;
        std::string value;
    };
    auto a = std::make_shared<AddArgs>();
    auto *add = sg->add_subcommand("add", "Add a project shader global. This saves project.godot.");
    add->add_option("name", a->name, "Shader global name.")->required();
    add->add_option("--type", a->type, "Shader global type, such as bool, int, float, vec2, vec3, vec4, color.")
        ->required();
    add->add_option("value", a->value, "Godot Variant encoded as a string.")->required();
    add->callback([a] {
        proto::ProjectShaderGlobalAddRequest req;
        req.name = a->name;
        req.type = a->type;
        req.value = a->value;
        const json r = call<proto::method::projectShaderGlobalAdd>(req);
        print_object(r, shader_global_fields(r));
    });

    auto s = std::make_shared<std::pair<std::string, std::string>>();
    auto *set = sg->add_subcommand("set", "Set a project shader global value. This saves project.godot.");
    set->add_option("name", s->first, "Shader global name.")->required();
    set->add_option("value", s->second, "Godot Variant encoded as a string.")->required();
    set->callback([s] {
        proto::ProjectShaderGlobalSetRequest req;
        req.name = s->first;
        req.value = s->second;
        const json r = call<proto::method::projectShaderGlobalSet>(req);
        print_object(r, shader_global_fields(r));
    });

    auto remove_name = std::make_shared<std::string>();
    auto *remove = sg->add_subcommand("remove", "Remove a project shader global. This saves project.godot.");
    remove->add_option("name", *remove_name, "Shader global name.")->required();
    remove->callback([remove_name] {
        proto::ProjectShaderGlobalRemoveRequest req;
        req.name = *remove_name;
        const json r = call<proto::method::projectShaderGlobalRemove>(req);
        print_object(r, shader_global_fields(r));
    });
}

void add_types_command(CLI::App *project) {
    struct TypesArgs {
        bool docs = false;
        std::optional<std::string> base_node;
    };
    auto a = std::make_shared<TypesArgs>();
    auto *types = project->add_subcommand("types", "List known project types.");
    types->add_flag("--docs", a->docs, "Include brief documentation for each type.");
    types->add_option("--basenode", a->base_node, "Limit results to this type and its subclasses.");
    types->callback([a] {
        proto::ProjectTypesRequest req;
        req.include_docs = a->docs;
        req.base_node = a->base_node;
        const json r = call<proto::method::projectTypes>(req);
        print_rows(r.value("types", json::array()), type_fields);
    });
}

void add_class_command(CLI::App *project) {
    struct ClassArgs {
        std::string name;
        bool inherited = false;
        bool docs = false;
    };
    auto a = std::make_shared<ClassArgs>();
    auto *cls = project->add_subcommand(
        "class", "Inspect one class: properties with defaults, methods, signals, enums, constants, inheritance.");
    cls->footer("Works for engine classes and script class_names. `inheritors` shows the subclasses.");
    cls->add_option("name", a->name, "Class name, such as CharacterBody2D or a script class_name.")->required();
    cls->add_flag("--inherited", a->inherited, "Include members inherited from ancestor classes (tagged with declared_in).");
    cls->add_flag("--docs", a->docs, "Attach documentation to the class and its members.");
    cls->callback([a] {
        proto::ClassInfoRequest req;
        req.name = a->name;
        req.include_inherited = a->inherited;
        req.include_docs = a->docs;
        const json r = call<proto::method::classInfo>(req);
        print_object(r, class_fields(r));
    });
}

} // namespace

void add_project_commands(CLI::App &app) {
    auto *project = app.add_subcommand("project", "Project-related commands.");
    project->require_subcommand(1);

    auto *destination = project->add_subcommand("destination", "Project run destinations.");
    destination->require_subcommand(1);
    destination->add_subcommand("list", "List available project run destinations.")->callback([] {
        const json result = call<proto::method::projectDestinationList>({});
        const json destinations = result.value("destinations", json::array());
        std::vector<Fields> rows;
        for (const auto &d : destinations)
            rows.push_back(destination_fields(d));
        print_list(destinations, rows);
    });

    add_run_command(project);

    project->add_subcommand("stop", "Stop the running project.")->callback([] {
        const json result = call<proto::method::projectStop>({});
        print_object(result, fields_of(result, {"stopped"}));
    });

    add_setting_commands(project);
    add_autoload_commands(project);
    add_shader_global_commands(project);
    add_types_command(project);
    add_class_command(project);
}

} // namespace xo::cli
