// The vocabulary that the editor (XoDebuggerPlugin) and the running game
// (XoGameAgent) share. Both ends are this same library, so the request and
// reply structs of the protocol travel as JSON strings over the Godot remote
// debugger. Port of Xogot/Editor/Automation/GameAutomationProtocol.swift.
//
// Messages:
//   editor -> game   "xo:<op>"   [id, params_json]
//   game -> editor   "xo:reply"  [id, ok, payload_json, error]
//   game -> editor   "xo:hello"  [protocol_version, pid, ops_json]
#pragma once

#include <string>
#include <utility>
#include <vector>

#include <godot_cpp/variant/variant.hpp>

#include "xo_protocol.hpp"

namespace xo::game {

constexpr const char *kCapture = "xo";
constexpr const char *kReplyMessage = "xo:reply";
constexpr const char *kHelloMessage = "xo:hello";
constexpr int kProtocolVersion = 1;
constexpr std::size_t kMaxValueLength = 2048;
constexpr std::size_t kMaxEvalResultLength = 256 * 1024;
constexpr std::size_t kMaxTreeNodes = 5000;
constexpr int kDefaultTreeDepth = 6;
constexpr int kDefaultEvalTimeoutMs = 10000;
/// No process_frame for this long means that the game is at a breakpoint (or
/// is frozen), so frame-timed work cannot continue.
constexpr std::uint64_t kStalledFrameMsec = 500;

/// The operations that the agent answers.
const std::vector<std::string> &ops();

/// The reply of the `ping` op.
struct Ping {
    int protocol_version = kProtocolVersion;
    std::int64_t pid = 0;
    std::int64_t frame = 0;
    bool paused = false;
    std::string main_loop;
};
void to_json(json &j, const Ping &v);
void from_json(const json &j, Ping &v);

/// The reply of the `frame` op.
struct FrameStatus {
    bool suspended = false;
    std::int64_t process_ticks = 0;
    std::int64_t frame = 0;
};
void to_json(json &j, const FrameStatus &v);
void from_json(const json &j, FrameStatus &v);

/// Cuts text that is longer than `limit` characters and adds "…".
std::string clip(const std::string &text, std::size_t limit);

/// The Godot text literal of a value (var_to_str), clipped.
std::string variant_string(const godot::Variant &value, std::size_t limit = kMaxValueLength);

/// "int", "Vector2", or the class name of an object. "null" for nil.
std::string variant_type_name(const godot::Variant &value);

/// Reads the Performance monitors. Empty `names` reads every built-in monitor
/// and every numeric custom monitor. Otherwise it reads the named monitors
/// (snake_case built-in names or custom monitor ids) and returns the names it
/// does not know in `unknown`.
std::vector<proto::GamePerfEntry> collect_performance(const std::vector<std::string> &names,
                                                      std::vector<std::string> &unknown);

/// Wraps user code into a script that the game can instantiate. The agent
/// sets `tree` and `root` on the instance, then calls `_run()`. It throws
/// RpcError when the code is empty.
std::string wrap_eval_source(const std::string &mode, const std::string &code);

/// Fills in `kind` of an input event that does not have one (from its keys),
/// and reads "press" as "pressed", the same as the Swift decoder. Throws
/// RpcError(InvalidParams) when the kind cannot be found.
void normalize_input_events(json &params);

} // namespace xo::game
