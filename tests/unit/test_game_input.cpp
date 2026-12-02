// The frame schedule of `game input`, which the agent and both timeouts share.
#include <doctest.h>

#include "game_input.hpp"

using namespace xo;

namespace {

proto::GameInputEvent key(const char *name, std::int64_t frame, bool tap, std::optional<bool> pressed = {}) {
    proto::GameInputEvent e;
    e.kind = "key";
    e.key = name;
    e.frame = frame;
    e.tap = tap;
    e.pressed = pressed;
    return e;
}

} // namespace

TEST_CASE("taps of one key at frame 0 take two frames each") {
    std::vector<proto::GameInputEvent> events(300, key("Right", 0, true));
    const auto plan = game::schedule_input(events, 0);
    REQUIRE(plan.frames.size() == 300);
    CHECK(plan.frames[0] == 0);
    CHECK(plan.frames[1] == 2);
    CHECK(plan.frames[299] == 598);
    CHECK(plan.end_frame == 599);
    // 600 frames at 30 fps, two times: 40 s, and not the 5 s minimum.
    CHECK(game::input_timeout_ms(events, 0) == 40000);
}

TEST_CASE("a release comes at least one frame after its press") {
    std::vector<proto::GameInputEvent> events = {key("a", 0, false, true), key("A", 0, false, false),
                                                 key("a", 0, true)};
    const auto plan = game::schedule_input(events, 3);
    CHECK(plan.frames == std::vector<std::int64_t>{0, 1, 2});
    CHECK(plan.end_frame == 3 + 3);
}

TEST_CASE("other events keep their frame, and short scripts get 5 s") {
    proto::GameInputEvent action;
    action.kind = "action";
    action.action = "jump";
    action.frame = 7;
    std::vector<proto::GameInputEvent> events = {action, key("Space", 0, true)};
    const auto plan = game::schedule_input(events, 0);
    CHECK(plan.frames == std::vector<std::int64_t>{7, 0});
    CHECK(plan.end_frame == 7);
    CHECK(game::input_timeout_ms(events, 0) == 5000);
}
