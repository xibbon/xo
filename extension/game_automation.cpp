#include "game_automation.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <regex>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/classes/performance.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "godot_util.hpp"

using namespace godot;

namespace xo::game {

const std::vector<std::string> &ops() {
    static const std::vector<std::string> list = {"ping",   "tree", "node", "ui_list",    "input",
                                                  "actions", "eval", "perf", "screenshot", "frame"};
    return list;
}

void to_json(json &j, const Ping &v) {
    j = {{"protocol_version", v.protocol_version},
         {"pid", v.pid},
         {"frame", v.frame},
         {"paused", v.paused},
         {"main_loop", v.main_loop}};
}

void from_json(const json &j, Ping &v) {
    v.protocol_version = j.value("protocol_version", 0);
    v.pid = j.value("pid", std::int64_t(0));
    v.frame = j.value("frame", std::int64_t(0));
    v.paused = j.value("paused", false);
    v.main_loop = j.value("main_loop", std::string());
}

void to_json(json &j, const FrameStatus &v) {
    j = {{"suspended", v.suspended}, {"process_ticks", v.process_ticks}, {"frame", v.frame}};
}

void from_json(const json &j, FrameStatus &v) {
    v.suspended = j.value("suspended", false);
    v.process_ticks = j.value("process_ticks", std::int64_t(0));
    v.frame = j.value("frame", std::int64_t(0));
}

std::string clip(const std::string &text, std::size_t limit) {
    // Count UTF-8 characters, not bytes, the same as Swift String.count.
    std::size_t chars = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
            if (chars == limit)
                return text.substr(0, i) + "…";
            ++chars;
        }
    }
    return text;
}

std::string variant_string(const Variant &value, std::size_t limit) {
    if (value.get_type() == Variant::NIL)
        return "null";
    return clip(to_std(UtilityFunctions::var_to_str(value)), limit);
}

std::string variant_type_name(const Variant &value) {
    if (value.get_type() == Variant::NIL)
        return "null";
    if (value.get_type() == Variant::OBJECT) {
        Object *object = value;
        if (object != nullptr)
            return to_std(object->get_class());
    }
    return to_std(Variant::get_type_name(value.get_type()));
}

namespace {

// Performance.Monitor has no name list, so the names are here. The value of
// each one comes from ClassDB at run time, so a monitor that the running
// Godot does not have is left out, and a newer one is found by name.
const char *kMonitorNames[] = {
    "time_fps",
    "time_process",
    "time_physics_process",
    "time_navigation_process",
    "memory_static",
    "memory_static_max",
    "memory_message_buffer_max",
    "object_count",
    "object_resource_count",
    "object_node_count",
    "object_orphan_node_count",
    "render_total_objects_in_frame",
    "render_total_primitives_in_frame",
    "render_total_draw_calls_in_frame",
    "render_video_mem_used",
    "render_texture_mem_used",
    "render_buffer_mem_used",
    "physics_2d_active_objects",
    "physics_2d_collision_pairs",
    "physics_2d_island_count",
    "physics_3d_active_objects",
    "physics_3d_collision_pairs",
    "physics_3d_island_count",
    "audio_output_latency",
    "navigation_active_maps",
    "navigation_region_count",
    "navigation_agent_count",
    "navigation_link_count",
    "navigation_polygon_count",
    "navigation_edge_count",
    "navigation_edge_merge_count",
    "navigation_edge_connection_count",
    "navigation_edge_free_count",
    "navigation_obstacle_count",
    "pipeline_compilations_canvas",
    "pipeline_compilations_mesh",
    "pipeline_compilations_surface",
    "pipeline_compilations_draw",
    "pipeline_compilations_specialization",
    "navigation_2d_active_maps",
};

std::string upper(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string lower_trimmed(const std::string &s) {
    std::string out;
    const auto b = s.find_first_not_of(" \t");
    if (b == std::string::npos)
        return out;
    const auto e = s.find_last_not_of(" \t");
    out = s.substr(b, e - b + 1);
    for (char &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

/// The built-in monitors that this Godot has, in the order of kMonitorNames.
const std::vector<std::pair<std::string, std::int64_t>> &builtin_monitors() {
    static std::vector<std::pair<std::string, std::int64_t>> list;
    static bool ready = false;
    if (!ready) {
        ClassDBSingleton *db = ClassDBSingleton::get_singleton();
        for (const char *name : kMonitorNames) {
            const String constant = to_godot(upper(name));
            if (db->class_has_integer_constant("Performance", constant))
                list.emplace_back(name, db->class_get_integer_constant("Performance", constant));
        }
        ready = true;
    }
    return list;
}

bool numeric(const Variant &v, double &out) {
    if (v.get_type() == Variant::FLOAT) {
        out = v;
        return std::isfinite(out);
    }
    if (v.get_type() == Variant::INT || v.get_type() == Variant::BOOL) {
        out = static_cast<double>(static_cast<std::int64_t>(v));
        return true;
    }
    return false;
}

} // namespace

std::vector<proto::GamePerfEntry> collect_performance(const std::vector<std::string> &names,
                                                      std::vector<std::string> &unknown) {
    Performance *perf = Performance::get_singleton();
    std::vector<proto::GamePerfEntry> entries;
    std::map<std::string, StringName> custom;
    const TypedArray<StringName> custom_names = perf->get_custom_monitor_names();
    for (int64_t i = 0; i < custom_names.size(); ++i) {
        const StringName name = custom_names[i];
        custom[to_std(String(name))] = name;
    }
    auto read = [perf](std::int64_t id) {
        return perf->get_monitor(static_cast<Performance::Monitor>(id));
    };
    if (names.empty()) {
        for (const auto &[name, id] : builtin_monitors())
            entries.push_back({name, read(id)});
        for (const auto &[name, id] : custom) {
            double value = 0;
            if (numeric(perf->get_custom_monitor(id), value))
                entries.push_back({name, value});
        }
        return entries;
    }
    for (const auto &requested : names) {
        const std::string key = lower_trimmed(requested);
        const auto &builtin = builtin_monitors();
        auto match = std::find_if(builtin.begin(), builtin.end(), [&](const auto &m) { return m.first == key; });
        if (match != builtin.end()) {
            entries.push_back({match->first, read(match->second)});
            continue;
        }
        auto it = custom.find(requested);
        if (it == custom.end())
            it = custom.find(key);
        if (it == custom.end()) {
            unknown.push_back(requested);
            continue;
        }
        double value = 0;
        if (numeric(perf->get_custom_monitor(it->second), value))
            entries.push_back({requested, value});
        else
            unknown.push_back(requested + " (non-numeric)");
    }
    return entries;
}

namespace {

std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::vector<std::string> split_lines(const std::string &s) {
    std::vector<std::string> out;
    std::string line;
    for (char c : s) {
        if (c == '\n') {
            out.push_back(line);
            line.clear();
        } else {
            line += c;
        }
    }
    out.push_back(line);
    return out;
}

bool is_complete_source(const std::string &code) {
    for (const auto &raw : split_lines(code)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#')
            continue;
        return line == "@tool" || line.rfind("extends ", 0) == 0 || line.rfind("class_name ", 0) == 0;
    }
    return false;
}

} // namespace

std::string wrap_eval_source(const std::string &mode, const std::string &code) {
    const std::string trimmed = trim(code);
    if (trimmed.empty())
        throw RpcError(err::InvalidParams, "GDScript code can not be empty");
    const std::string header = "extends RefCounted\n\nvar tree: SceneTree\nvar root: Window\n\n";
    if (mode == "expression") {
        // In parentheses, so a statement after the first line is a parse
        // error and the editor runs the code as a script.
        std::string body = "\treturn (";
        for (const auto &line : split_lines(trimmed))
            body += "\n\t\t" + line;
        return header + "func _run():\n" + body + "\n\t)\n";
    }
    if (is_complete_source(trimmed))
        return trimmed;
    // (^|\n) in place of std::regex::multiline, which MSVC does not have.
    static const std::regex run_function(R"((^|\n)\s*func\s+_run\s*\()");
    if (std::regex_search(trimmed, run_function))
        return header + code;
    std::string body;
    bool first = true;
    for (const auto &line : split_lines(code)) {
        body += (first ? "" : "\n") + std::string("\t") + line;
        first = false;
    }
    return header + "func _run():\n" + body + "\n";
}

void normalize_input_events(json &params) {
    if (!params.is_object() || !params.contains("events") || !params["events"].is_array())
        return;
    for (auto &event : params["events"]) {
        if (!event.is_object())
            continue;
        if (!event.contains("pressed") && event.contains("press"))
            event["pressed"] = event["press"];
        event.erase("press");
        if (event.contains("kind"))
            continue;
        auto has = [&](const char *key) { return event.contains(key) && !event[key].is_null(); };
        if (has("key"))
            event["kind"] = "key";
        else if (has("action"))
            event["kind"] = "action";
        else if (has("button"))
            event["kind"] = "mouse_button";
        else if (has("joy_button"))
            event["kind"] = "joy_button";
        else if (has("axis"))
            event["kind"] = "joy_axis";
        else if (has("x") || has("y") || has("rel_x") || has("rel_y"))
            event["kind"] = "mouse_motion";
        else
            throw RpcError(err::InvalidParams, "input step needs kind, key, button, joy_button, axis, action, or x/y");
    }
}

} // namespace xo::game
