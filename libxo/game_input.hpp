// The frame schedule of a `game input` request. The game agent delivers the
// events on these frames, and the editor and the CLI compute their timeouts
// from the same schedule, so a long sequence does not time out early.
#pragma once

#include <cstdint>
#include <vector>

#include "xo_protocol.hpp"

namespace xo::game {

struct InputSchedule {
    /// The frame of each event, relative to the first frame of the request.
    /// A tap presses on this frame and releases on the next one.
    std::vector<std::int64_t> frames;
    /// The frame of the reply, relative to the first frame: the last event
    /// (the release of a tap) plus wait_frames.
    std::int64_t end_frame = 0;
};

/// Keys keep an order: a tap of a key takes 2 frames before the next event of
/// the same key, and a release comes at least 1 frame after its press.
InputSchedule schedule_input(const std::vector<proto::GameInputEvent> &events, std::int64_t wait_frames);

/// The time that the editor waits for the reply of the agent: two frames of
/// time at 30 fps for each frame of the schedule, and never less than 5 s.
std::int64_t input_timeout_ms(const std::vector<proto::GameInputEvent> &events, std::int64_t wait_frames);

} // namespace xo::game
