// The JSON input script of `xo game input sequence` (GameInputScript and the
// XogotGameInputEvent decoder in the Swift xo).
//
// This file has no CLI dependencies, so the unit tests include it directly.
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "xo_protocol.hpp"

namespace xo::cli {

/// A bad input script. The message tells which step is bad.
class GameInputScriptError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct GameInputScript {
    std::vector<proto::GameInputEvent> steps;
    std::optional<std::int64_t> wait_frames;
};

/// Decodes one step like the Swift XogotGameInputEvent decoder:
/// - `press` is an alias of `pressed`.
/// - When `kind` is not given, the first of key, action, button, joy_button,
///   axis, or x/y/rel_x/rel_y sets it.
/// The result always has a kind, so the server does not have to infer it.
inline proto::GameInputEvent parse_game_input_event(const json &j) {
    if (!j.is_object())
        throw GameInputScriptError("an input step must be a JSON object");
    proto::GameInputEvent event;
    try {
        j.get_to(event);
        if (!event.pressed) {
            auto it = j.find("press");
            if (it != j.end() && !it->is_null())
                event.pressed = it->get<bool>();
        }
    } catch (const std::exception &e) {
        throw GameInputScriptError(e.what());
    }
    auto has = [&j](const char *key) {
        auto it = j.find(key);
        return it != j.end() && !it->is_null();
    };
    if (has("kind"))
        return event;
    if (event.key)
        event.kind = "key";
    else if (event.action)
        event.kind = "action";
    else if (event.button)
        event.kind = "mouse_button";
    else if (event.joy_button)
        event.kind = "joy_button";
    else if (event.axis)
        event.kind = "joy_axis";
    else if (event.x || event.y || event.rel_x || event.rel_y)
        event.kind = "mouse_motion";
    else
        throw GameInputScriptError("input step needs kind, key, button, joy_button, axis, action, or x/y");
    return event;
}

/// Parses a script: a JSON array of steps, or {"steps": [...], "wait_frames": N}.
inline GameInputScript parse_game_input_script(const std::string &text) {
    json j;
    try {
        j = json::parse(text);
    } catch (const json::exception &e) {
        throw GameInputScriptError(std::string("the input script is not valid JSON: ") + e.what());
    }
    // Find the shape first, so that a bad element does not show as a
    // "steps is missing" error.
    const json *steps = nullptr;
    GameInputScript script;
    if (j.is_array()) {
        steps = &j;
    } else if (j.is_object()) {
        auto it = j.find("steps");
        if (it == j.end() || !it->is_array())
            throw GameInputScriptError("the input script needs a \"steps\" array");
        steps = &*it;
        auto wait = j.find("wait_frames");
        if (wait != j.end() && !wait->is_null()) {
            if (!wait->is_number_integer())
                throw GameInputScriptError("\"wait_frames\" must be an integer");
            script.wait_frames = wait->get<std::int64_t>();
        }
    } else {
        throw GameInputScriptError("the input script must be a JSON array of steps or an object with \"steps\"");
    }
    for (std::size_t i = 0; i < steps->size(); ++i) {
        try {
            script.steps.push_back(parse_game_input_event((*steps)[i]));
        } catch (const GameInputScriptError &e) {
            throw GameInputScriptError("input step " + std::to_string(i) + ": " + e.what());
        }
    }
    return script;
}

} // namespace xo::cli
