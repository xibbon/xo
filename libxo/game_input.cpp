#include "game_input.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>

namespace xo::game {

namespace {

constexpr std::int64_t kMaxFrames = 1000000;

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

InputSchedule schedule_input(const std::vector<proto::GameInputEvent> &events, std::int64_t wait_frames) {
    InputSchedule schedule;
    std::int64_t last = 0;
    std::map<std::string, std::int64_t> key_press_frames;
    std::map<std::string, std::int64_t> key_next_frames;
    for (const auto &event : events) {
        std::int64_t at = std::clamp<std::int64_t>(event.frame, 0, kMaxFrames);
        if (event.kind == "key" && event.key) {
            const std::string key = lower(*event.key);
            auto next = key_next_frames.find(key);
            if (next != key_next_frames.end())
                at = std::max(at, next->second);
            if (event.tap) {
                key_press_frames.erase(key);
                key_next_frames[key] = at + 2;
            } else if (event.pressed == false) {
                auto pressed_at = key_press_frames.find(key);
                if (pressed_at != key_press_frames.end()) {
                    at = std::max(at, pressed_at->second + 1);
                    key_press_frames.erase(pressed_at);
                }
                key_next_frames[key] = at + 1;
            } else {
                key_press_frames[key] = at;
            }
        }
        schedule.frames.push_back(at);
        last = std::max(last, event.tap ? at + 1 : at);
    }
    schedule.end_frame = last + std::clamp<std::int64_t>(wait_frames, 0, kMaxFrames);
    return schedule;
}

std::int64_t input_timeout_ms(const std::vector<proto::GameInputEvent> &events, std::int64_t wait_frames) {
    const double frames = static_cast<double>(schedule_input(events, wait_frames).end_frame + 1);
    return static_cast<std::int64_t>(std::max(5.0, frames / 30.0 * 2.0) * 1000.0);
}

} // namespace xo::game
