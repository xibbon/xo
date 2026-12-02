// The input script parser of `xo game input sequence`.
#include <doctest.h>

#include <string>

#include "../../cli/game_input_script.hpp"

using namespace xo;
using namespace xo::cli;

TEST_CASE("an input script can be a bare array of steps") {
    const auto script = parse_game_input_script(
        R"([{"frame":0,"action":"jump","tap":true},{"frame":10,"key":"Right","press":true},{"x":1,"y":2}])");
    REQUIRE(script.steps.size() == 3);
    CHECK_FALSE(script.wait_frames.has_value());
    CHECK(script.steps[0].kind == "action");
    CHECK(script.steps[0].tap);
    CHECK(script.steps[1].kind == "key");
    CHECK(script.steps[1].frame == 10);
    REQUIRE(script.steps[1].pressed.has_value());
    CHECK(*script.steps[1].pressed);
    CHECK(script.steps[2].kind == "mouse_motion");
    // Every event that the CLI sends has an explicit kind.
    CHECK(json(script.steps[2])["kind"] == "mouse_motion");
}

TEST_CASE("an input script can be an object with steps and wait_frames") {
    const auto script = parse_game_input_script(
        R"({"steps":[{"button":"left"},{"joy_button":1,"pressed":false},{"axis":0,"value":-1},{"rel_x":-5,"rel_y":3}],
            "wait_frames":12})");
    REQUIRE(script.steps.size() == 4);
    REQUIRE(script.wait_frames.has_value());
    CHECK(*script.wait_frames == 12);
    CHECK(script.steps[0].kind == "mouse_button");
    CHECK(script.steps[1].kind == "joy_button");
    CHECK_FALSE(*script.steps[1].pressed);
    CHECK(script.steps[2].kind == "joy_axis");
    CHECK(*script.steps[2].value == -1.0);
    CHECK(script.steps[3].kind == "mouse_motion");
}

TEST_CASE("an explicit kind wins, and `pressed` wins over `press`") {
    const auto script = parse_game_input_script(R"([{"kind":"key","key":"A","pressed":true,"press":false}])");
    CHECK(script.steps[0].kind == "key");
    CHECK(*script.steps[0].pressed);
}

TEST_CASE("bad input scripts give an error that names the step") {
    auto message = [](const std::string &text) {
        try {
            parse_game_input_script(text);
        } catch (const GameInputScriptError &e) {
            return std::string(e.what());
        }
        return std::string();
    };
    CHECK(message(R"([{"key":"A"},{"frame":3}])") ==
          "input step 1: input step needs kind, key, button, joy_button, axis, action, or x/y");
    CHECK(message(R"([{"kind":"teleport"}])").rfind("input step 0: ", 0) == 0);
    CHECK(message(R"([{"key":42}])").rfind("input step 0: ", 0) == 0);
    CHECK(message(R"({"wait_frames":3})") == "the input script needs a \"steps\" array");
    CHECK(message("[").rfind("the input script is not valid JSON", 0) == 0);
    CHECK(message("42") == "the input script must be a JSON array of steps or an object with \"steps\"");
}
