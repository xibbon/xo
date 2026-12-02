// animation verbs (port of CommandsXo/xoCmdAnimation.swift).
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

// ---------------------------------------------------------------------------
// Output (the xoOutputFields of the Swift result types)

const std::vector<std::string> kPlayerFields = {"player_path", "player_name"};
const std::vector<std::string> kEntryFields = {"player_path", "animation", "length",
                                               "loop",        "loop_mode", "track_count"};
const std::vector<std::string> kTrackResultFields = {"player_path", "animation", "track_index", "track_type", "path"};
const std::vector<std::string> kKeyResultFields = {"player_path", "animation", "track_index", "key_index", "time"};
const std::vector<std::string> kIssueFields = {"animation", "track_index", "path", "problem"};

/// A number as Swift prints a Double ("1.0", "0.5").
std::string number_text(const json &value) {
    if (!value.is_number())
        return field_text(value);
    std::string s = json(value.get<double>()).dump();
    return s;
}

Fields entry_fields(const json &entry) {
    Fields f = fields_of(entry, kEntryFields);
    f[2].second = number_text(entry.value("length", json(0.0)));
    return f;
}

Fields track_entry_fields(const json &track) {
    Fields f = fields_of(track, {"index", "type", "path", "enabled", "interpolation", "key_count"});
    std::string keys;
    for (const auto &k : track.value("keys", json::array()))
        keys += (keys.empty() ? "" : "; ") + number_text(k.value("time", json(0.0))) + "s=" + k.value("value", "");
    f.emplace_back("keys", keys);
    return f;
}

/// printAnimationDetail: JSON prints the reply; the other formats print the
/// entry, then the tracks.
void print_detail(const json &result) {
    if (options().format() == OutputFormat::Json) {
        print_json(result);
        return;
    }
    const json entry = result.value("entry", json::object());
    print_object(entry, entry_fields(entry));
    const json tracks = result.value("tracks", json::array());
    std::vector<Fields> rows;
    for (const auto &t : tracks)
        rows.push_back(track_entry_fields(t));
    print_list(tracks, rows);
}

void print_track_result(const json &result) { print_object(result, fields_of(result, kTrackResultFields)); }

void print_preview(const json &result) {
    Fields f = fields_of(result, {"player_path", "playing", "current_animation", "position"});
    f[3].second = number_text(result.value("position", json(0.0)));
    print_object(result, f);
}

// ---------------------------------------------------------------------------
// JSON specs (decodeAnimationSpec)

json load_spec(const std::optional<std::string> &inline_json, const std::optional<std::string> &file) {
    std::string text;
    if (inline_json && !inline_json->empty()) {
        text = *inline_json;
    } else if (file && !file->empty()) {
        std::ifstream in(*file, std::ios::binary);
        if (!in)
            throw XoError("Could not read " + *file);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        text = buffer.str();
    } else {
        throw XoError("Provide the JSON inline or with --file.", exit_code::Usage);
    }
    json spec;
    try {
        spec = json::parse(text);
    } catch (const json::exception &e) {
        throw XoError(std::string("Invalid JSON: ") + e.what(), exit_code::Usage);
    }
    if (!spec.is_array())
        throw XoError("Invalid JSON: Expected to decode Array but found another value instead.", exit_code::Usage);
    return spec;
}

[[noreturn]] void invalid(const std::string &detail) { throw XoError("Invalid JSON: " + detail, exit_code::Usage); }

double number_of(const json &item, const char *key, const char *alias, const std::string &missing) {
    for (const char *k : {key, alias}) {
        if (k == nullptr || !item.contains(k) || item[k].is_null())
            continue;
        if (!item[k].is_number())
            invalid(std::string("Expected to decode Double for key '") + k + "'.");
        return item[k].get<double>();
    }
    if (missing.empty())
        return 0;
    invalid(missing);
}

std::optional<std::string> string_of(const json &item, const char *key, const char *alias = nullptr) {
    for (const char *k : {key, alias}) {
        if (k == nullptr || !item.contains(k) || item[k].is_null())
            continue;
        if (!item[k].is_string())
            invalid(std::string("Expected to decode String for key '") + k + "'.");
        return item[k].get<std::string>();
    }
    return std::nullopt;
}

void require_object(const json &item) {
    if (!item.is_object())
        invalid("Expected to decode Dictionary but found another value instead.");
}

/// XogotAnimationKeySpec: {"time"|"t", "value"|"v", "transition" (default 1)}.
std::vector<proto::AnimationKeySpec> key_specs(const json &spec) {
    std::vector<proto::AnimationKeySpec> out;
    for (const auto &item : spec) {
        require_object(item);
        proto::AnimationKeySpec k;
        k.time = number_of(item, "time", "t", "key needs a time (t)");
        const auto value = string_of(item, "value", "v");
        if (!value)
            invalid("key needs a value (v)");
        k.value = *value;
        k.transition = item.contains("transition") && !item["transition"].is_null()
                           ? number_of(item, "transition", nullptr, "")
                           : 1.0;
        out.push_back(std::move(k));
    }
    return out;
}

/// XogotAnimationCallSpec: {"time"|"t", "method", "args": [literal, ...]}.
std::vector<proto::AnimationCallSpec> call_specs(const json &spec) {
    std::vector<proto::AnimationCallSpec> out;
    for (const auto &item : spec) {
        require_object(item);
        proto::AnimationCallSpec c;
        c.time = number_of(item, "time", "t", "call needs a time (t)");
        const auto method = string_of(item, "method");
        if (!method)
            invalid("No value associated with key 'method'.");
        c.method = *method;
        if (item.contains("args") && !item["args"].is_null()) {
            if (!item["args"].is_array())
                invalid("Expected to decode Array for key 'args'.");
            for (const auto &a : item["args"]) {
                if (!a.is_string())
                    invalid("Expected to decode String for key 'args'.");
                c.args.push_back(a.get<std::string>());
            }
        }
        out.push_back(std::move(c));
    }
    return out;
}

/// XogotAnimationTweenStep: {"path": "NODE:PROPERTY"} or {"node", "property"},
/// "from" (optional), "to", "duration" (default 1), "delay" (default 0),
/// "interpolation"|"ease".
std::vector<proto::AnimationTweenStep> tween_steps(const json &spec) {
    std::vector<proto::AnimationTweenStep> out;
    for (const auto &item : spec) {
        require_object(item);
        proto::AnimationTweenStep s;
        if (const auto combined = string_of(item, "path")) {
            const auto colon = combined->find(':');
            if (colon == std::string::npos)
                invalid("\"path\" must be NODE:PROPERTY (for example \"/Main/Sprite:modulate\"); use \"node\" and "
                        "\"property\" to give them separately");
            s.node_path = combined->substr(0, colon);
            s.property = combined->substr(colon + 1);
        } else {
            const auto node = string_of(item, "node");
            if (!node)
                invalid("No value associated with key 'node'.");
            const auto property = string_of(item, "property");
            if (!property)
                invalid("No value associated with key 'property'.");
            s.node_path = *node;
            s.property = *property;
        }
        s.from = string_of(item, "from");
        const auto to = string_of(item, "to");
        if (!to)
            invalid("No value associated with key 'to'.");
        s.to = *to;
        s.duration = item.contains("duration") && !item["duration"].is_null() ? number_of(item, "duration", nullptr, "")
                                                                              : 1.0;
        s.delay = number_of(item, "delay", nullptr, "");
        s.interpolation = string_of(item, "interpolation", "ease");
        out.push_back(std::move(s));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Verbs

void add_player_and_create(CLI::App *animation) {
    auto *player = animation->add_subcommand("player", "AnimationPlayer node commands.");
    player->require_subcommand(1);
    auto pc = std::make_shared<proto::AnimationPlayerCreateRequest>();
    pc->player_name = "AnimationPlayer";
    auto *cmd = player->add_subcommand("create", "Create an AnimationPlayer node.");
    cmd->add_option("parent_path", pc->parent_path, "Absolute parent node path in the active scene.")->required();
    cmd->add_option("--name", pc->player_name, "Name for the new AnimationPlayer node.")->capture_default_str();
    cmd->callback([pc] {
        const json result = call<proto::method::animationPlayerCreate>(*pc);
        print_object(result, fields_of(result, kPlayerFields));
    });

    struct CreateArgs {
        proto::AnimationCreateRequest req;
        bool overwrite = false;
    };
    auto cr = std::make_shared<CreateArgs>();
    cr->req.length = 1.0;
    cmd = animation->add_subcommand("create", "Create an animation in an AnimationPlayer.");
    cmd->add_option("player_path", cr->req.player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->add_option("animation", cr->req.animation, "Animation name.")->required();
    cmd->add_option("--length", cr->req.length, "Animation length in seconds.")->capture_default_str();
    cmd->add_flag("--loop", cr->req.loop, "Enable linear looping.");
    cmd->add_option("--loop-mode", cr->req.loop_mode, "Loop mode: none, linear, or pingpong (overrides --loop).");
    cmd->add_flag("--overwrite", cr->overwrite, "Replace the animation if it already exists.");
    cmd->callback([cr] {
        cr->req.overwrite = cr->overwrite;
        const json result = call<proto::method::animationCreate>(cr->req);
        print_object(result, entry_fields(result));
    });
}

void add_read_verbs(CLI::App *animation) {
    auto ls = std::make_shared<proto::AnimationListRequest>();
    auto *cmd = animation->add_subcommand("list", "List the animations of an AnimationPlayer.");
    cmd->add_option("player_path", ls->player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->callback([ls] {
        const json result = call<proto::method::animationList>(*ls);
        if (options().format() == OutputFormat::Json) {
            print_json(result);
            return;
        }
        const json animations = result.value("animations", json::array());
        std::vector<Fields> rows;
        for (const auto &a : animations)
            rows.push_back(entry_fields(a));
        print_list(animations, rows);
    });

    auto get = std::make_shared<proto::AnimationGetRequest>();
    cmd = animation->add_subcommand("get", "Show an animation with its tracks (and keys with --keys).");
    cmd->add_option("player_path", get->player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->add_option("animation", get->animation, "Animation name.")->required();
    cmd->add_flag("--keys", get->include_keys, "Include every key of every track.");
    cmd->callback([get] { print_detail(call<proto::method::animationGet>(*get)); });

    auto del = std::make_shared<proto::AnimationNameRequest>();
    cmd = animation->add_subcommand("delete", "Delete an animation.");
    cmd->add_option("player_path", del->player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->add_option("animation", del->animation, "Animation name.")->required();
    cmd->callback([del] {
        const json result = call<proto::method::animationDelete>(*del);
        print_object(result, fields_of(result, {"player_path", "animation", "deleted"}));
    });

    auto val = std::make_shared<proto::AnimationValidateRequest>();
    cmd = animation->add_subcommand("validate", "Report tracks whose node paths or properties do not resolve.");
    cmd->add_option("player_path", val->player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->add_option("animation", val->animation, "Animation name; all animations when omitted.");
    cmd->callback([val] {
        const json result = call<proto::method::animationValidate>(*val);
        if (options().format() == OutputFormat::Json) {
            print_json(result);
            return;
        }
        const json issues = result.value("issues", json::array());
        std::vector<Fields> rows;
        for (const auto &i : issues)
            rows.push_back(fields_of(i, kIssueFields));
        print_list(issues, rows);
        if (issues.empty())
            diag(std::to_string(result.value("checked_animations", 0)) + " animation(s) checked, no issues");
    });
}

void add_track_and_key(CLI::App *animation) {
    auto *track = animation->add_subcommand("track", "Animation track commands.");
    track->require_subcommand(1);

    auto add = std::make_shared<proto::AnimationTrackAddRequest>();
    auto *cmd = track->add_subcommand("add", "Add a track to an animation.");
    cmd->add_option("player_path", add->player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->add_option("animation", add->animation, "Animation name.")->required();
    cmd->add_option("--type", add->track_type, "Track type: value, position_3d, rotation_3d, scale_3d, method.")
        ->required();
    cmd->add_option("--node", add->node_path, "Animated node path stored in the track.")->required();
    cmd->add_option("--property", add->property, "Property name for value tracks.");
    cmd->callback([add] { print_track_result(call<proto::method::animationTrackAdd>(*add)); });

    struct PropertyArgs {
        proto::AnimationPropertyTrackRequest req;
        std::optional<std::string> keys, file;
        bool no_reset = false;
    };
    auto ap = std::make_shared<PropertyArgs>();
    cmd = track->add_subcommand("add-property", "Add a value track with all of its keys in one step.");
    cmd->footer("--keys is a JSON array like [{\"t\": 0, \"v\": \"Vector2(0, 0)\"}, {\"t\": 1, \"v\": "
                "\"Vector2(100, 0)\", \"transition\": 1}].");
    cmd->add_option("player_path", ap->req.player_path, "Absolute AnimationPlayer path in the active scene.")
        ->required();
    cmd->add_option("animation", ap->req.animation, "Animation name.")->required();
    cmd->add_option("node", ap->req.node_path,
                    "Animated node path (absolute scene path or relative to the player's root).")
        ->required();
    cmd->add_option("property", ap->req.property, "Property to animate, such as position or modulate.")->required();
    cmd->add_option("--keys", ap->keys, "JSON array of keys.");
    cmd->add_option("--file", ap->file, "Local JSON file with the keys.");
    cmd->add_option("--interpolation", ap->req.interpolation, "Interpolation: nearest, linear, or cubic.");
    cmd->add_option("--update-mode", ap->req.update_mode, "Value update mode: continuous, discrete, or capture.");
    cmd->add_flag("--no-reset", ap->no_reset, "Do not record the property's current value in the RESET animation.");
    cmd->callback([ap] {
        ap->req.keys = key_specs(load_spec(ap->keys, ap->file));
        if (ap->no_reset)
            ap->req.reset = false;
        print_track_result(call<proto::method::animationTrackAddProperty>(ap->req));
    });

    struct MethodArgs {
        proto::AnimationMethodTrackRequest req;
        std::optional<std::string> calls, file;
    };
    auto am = std::make_shared<MethodArgs>();
    cmd = track->add_subcommand("add-method", "Add a method-call track with all of its calls in one step.");
    cmd->footer("--calls is a JSON array like [{\"t\": 0.5, \"method\": \"play_sound\", \"args\": [\"\\\"jump\\\"\"]}]; "
                "args go through GD.str_to_var.");
    cmd->add_option("player_path", am->req.player_path, "Absolute AnimationPlayer path in the active scene.")
        ->required();
    cmd->add_option("animation", am->req.animation, "Animation name.")->required();
    cmd->add_option("node", am->req.node_path,
                    "Node whose methods are called (absolute scene path or relative to the player's root).")
        ->required();
    cmd->add_option("--calls", am->calls, "JSON array of calls.");
    cmd->add_option("--file", am->file, "Local JSON file with the calls.");
    cmd->callback([am] {
        am->req.calls = call_specs(load_spec(am->calls, am->file));
        print_track_result(call<proto::method::animationTrackAddMethod>(am->req));
    });

    auto *key = animation->add_subcommand("key", "Animation key commands.");
    key->require_subcommand(1);
    struct KeyArgs {
        proto::AnimationKeyAddRequest req;
        bool no_reset = false;
    };
    auto ka = std::make_shared<KeyArgs>();
    ka->req.transition = 1.0;
    cmd = key->add_subcommand("add", "Insert a key into an animation track.");
    cmd->add_option("player_path", ka->req.player_path, "Absolute AnimationPlayer path in the active scene.")
        ->required();
    cmd->add_option("animation", ka->req.animation, "Animation name.")->required();
    cmd->add_option("track_index", ka->req.track_index, "Zero-based track index.")->required();
    cmd->add_option("time", ka->req.time, "Key time in seconds.")->required();
    cmd->add_option("value", ka->req.value, "Value string to pass through GD.strToVar on the editor side.")->required();
    cmd->add_option("--transition", ka->req.transition, "Godot key transition.")->capture_default_str();
    cmd->add_flag("--no-reset", ka->no_reset, "Do not record the property's current value in the RESET animation.");
    cmd->callback([ka] {
        if (ka->no_reset)
            ka->req.reset = false;
        const json result = call<proto::method::animationKeyAdd>(ka->req);
        Fields f = fields_of(result, kKeyResultFields);
        f[4].second = number_text(result.value("time", json(0.0)));
        print_object(result, f);
    });
}

void add_playback(CLI::App *animation) {
    struct AutoplayArgs {
        proto::AnimationAutoplayRequest req;
        bool clear = false;
    };
    auto ap = std::make_shared<AutoplayArgs>();
    auto *cmd = animation->add_subcommand("autoplay", "Set or clear the animation that plays automatically.");
    cmd->add_option("player_path", ap->req.player_path, "Absolute AnimationPlayer path in the active scene.")
        ->required();
    cmd->add_option("animation", ap->req.animation, "Animation name. Omit with --clear.");
    cmd->add_flag("--clear", ap->clear, "Clear autoplay.");
    cmd->callback([ap] {
        if (ap->req.animation.has_value() == ap->clear)
            throw XoError("Pass an animation name or --clear.", exit_code::Usage);
        if (ap->clear)
            ap->req.animation.reset();
        const json result = call<proto::method::animationAutoplay>(ap->req);
        print_object(result, fields_of(result, {"player_path", "autoplay"}));
    });

    auto *preview = animation->add_subcommand("preview", "Play, pause, or stop an animation in the editor viewport.");
    preview->require_subcommand(1);
    auto play = std::make_shared<proto::AnimationPreviewRequest>();
    play->action = "play";
    cmd = preview->add_subcommand("play", "Play an animation in the editor.");
    cmd->add_option("player_path", play->player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->add_option("animation", play->animation, "Animation name; defaults to the assigned animation.");
    cmd->callback([play] { print_preview(call<proto::method::animationPreview>(*play)); });
    for (const auto &[action, help] : {std::pair<std::string, std::string>{"pause", "Pause the editor preview."},
                                       std::pair<std::string, std::string>{"stop", "Stop the editor preview."}}) {
        auto req = std::make_shared<proto::AnimationPreviewRequest>();
        req->action = action;
        cmd = preview->add_subcommand(action, help);
        cmd->add_option("player_path", req->player_path, "Absolute AnimationPlayer path in the active scene.")
            ->required();
        cmd->callback([req] { print_preview(call<proto::method::animationPreview>(*req)); });
    }
}

void add_generators(CLI::App *animation) {
    struct TweenArgs {
        proto::AnimationTweenRequest req;
        std::optional<std::string> spec, file;
    };
    auto tw = std::make_shared<TweenArgs>();
    auto *cmd = animation->add_subcommand("tween", "Create a multi-track animation from tween-style steps.");
    cmd->footer("--spec is a JSON array of steps: {\"path\": \"/Main/Sprite:modulate\", \"from\": \"Color(1,1,1,0)\", "
                "\"to\": \"Color(1,1,1,1)\", \"duration\": 0.5, \"delay\": 0, \"interpolation\": "
                "\"linear|cubic|nearest\"}. `from` defaults to the node's current value; `node` + `property` can "
                "replace `path`. Values go through GD.str_to_var, so quote strings as '\"text\"'.");
    cmd->add_option("player_path", tw->req.player_path, "Absolute AnimationPlayer path in the active scene.")
        ->required();
    cmd->add_option("animation", tw->req.animation, "Animation name.")->required();
    cmd->add_option("--spec", tw->spec, "JSON array of tween steps.");
    cmd->add_option("--file", tw->file, "Local JSON file with the steps.");
    cmd->add_option("--length", tw->req.length, "Animation length; defaults to the end of the last step.");
    cmd->add_option("--loop-mode", tw->req.loop_mode, "Loop mode: none, linear, or pingpong.");
    cmd->add_flag("--overwrite", tw->req.overwrite, "Replace the animation if it already exists.");
    cmd->callback([tw] {
        tw->req.steps = tween_steps(load_spec(tw->spec, tw->file));
        print_detail(call<proto::method::animationTween>(tw->req));
    });

    auto pr = std::make_shared<proto::AnimationPresetRequest>();
    pr->duration = 0.5;
    cmd = animation->add_subcommand("preset", "Create a fade-in, fade-out, slide, shake, or pulse animation for a node.");
    cmd->footer("fade-in/fade-out animate modulate (CanvasItem targets); slide moves the node in from --amount "
                "(Vector2/Vector3 offset, default 200 px / 1 m); shake jitters position by --amount (default 8 px / "
                "0.1 m); pulse scales by --amount (multiplier, default 1.15).");
    cmd->add_option("player_path", pr->player_path, "Absolute AnimationPlayer path in the active scene.")->required();
    cmd->add_option("animation", pr->animation, "Animation name.")->required();
    cmd->add_option("preset", pr->preset, "fade-in, fade-out, slide, shake, or pulse.")->required();
    cmd->add_option("--target", pr->target_path, "Absolute path of the node to animate.")->required();
    cmd->add_option("--duration", pr->duration, "Duration in seconds.")->capture_default_str();
    cmd->add_option("--amount", pr->amount, "Offset, jitter, or scale multiplier depending on the preset.")
        ->allow_extra_args(false);
    cmd->add_option("--loop-mode", pr->loop_mode, "Loop mode: none, linear, or pingpong.");
    cmd->add_flag("--overwrite", pr->overwrite, "Replace the animation if it already exists.");
    cmd->callback([pr] { print_detail(call<proto::method::animationPreset>(*pr)); });
}

} // namespace

void add_animation_commands(CLI::App &app) {
    auto *animation = app.add_subcommand("animation", "AnimationPlayer authoring commands.");
    animation->require_subcommand(1);
    add_player_and_create(animation);
    add_read_verbs(animation);
    add_track_and_key(animation);
    add_playback(animation);
    add_generators(animation);
}

} // namespace xo::cli
