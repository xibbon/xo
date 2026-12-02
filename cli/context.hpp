// Global options, output formatting, exit codes and the connection to an
// editor instance. It mirrors CommandsXo/XoRuntime.swift and xoFormatter.swift.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "protocol.hpp"
#include "registry.hpp"
#include "rpc_client.hpp"
#include "xo_protocol.hpp"

namespace xo::cli {

/// Exit codes beyond 0 (success), 1 (any error) and 64 (usage). They match
/// XoExitCode in CommandsXo/XoRuntime.swift where one exists.
namespace exit_code {
constexpr int Success = 0;
constexpr int Failure = 1;
constexpr int MissingDependency = 4;
constexpr int DoctorRegistryProbeFailed = 12;
constexpr int DoctorInstanceProbeFailed = 13;
constexpr int GodotNotFound = 15;
constexpr int AddonNotInstalled = 16;
constexpr int ExportValidationFailed = 20;
constexpr int ExportFailed = 21;
constexpr int BatchValidationFailed = 30;
constexpr int BatchStepFailed = 31;
constexpr int BatchRollbackIncomplete = 32;
constexpr int TestsFailed = 40;
constexpr int Usage = 64;
} // namespace exit_code

/// An error that ends the command with a message on stderr and an exit code.
class XoError : public std::runtime_error {
public:
    explicit XoError(const std::string &message, int code = exit_code::Failure)
        : std::runtime_error(message), code_(code) {}
    int code() const { return code_; }

private:
    int code_;
};

enum class OutputFormat { Json, Table, Markdown };

struct GlobalOptions {
    std::string output = "json";
    bool pretty = false;
    bool verbose = false;
    std::string app;
    std::string connect;
    std::string token;
    int timeout_ms = 30000;

    OutputFormat format() const;
};

GlobalOptions &options();

/// Prints a diagnostic line to stderr when --verbose is set.
void verbose(const std::string &line);
/// Prints a line to stderr.
void diag(const std::string &line);

// ---------------------------------------------------------------------------
// Output

using Fields = std::vector<std::pair<std::string, std::string>>;

/// Converts a JSON scalar to the text a table cell shows.
std::string field_text(const json &value);

/// Takes the named keys from an object, in order, as table fields.
Fields fields_of(const json &object, const std::vector<std::string> &keys);

/// Table fields of one DebugConsoleEntry (see xoCmdDebug.swift). It is used by
/// `editor output`, `debug console`, `debug errors` and `game console`.
Fields console_entry_fields(const json &entry);

/// Prints one value: sorted-key JSON, or field/value rows for table and markdown.
void print_object(const json &value, const Fields &fields);
/// Prints a list: a JSON array, or one row per item for table and markdown.
void print_list(const json &values, const std::vector<Fields> &rows);
/// Prints JSON in the selected style (compact or --pretty).
void print_json(const json &value);

// ---------------------------------------------------------------------------
// Instances

/// Instance info fields for table and markdown output (see XoCmdPing.swift).
Fields instance_fields(const json &info);

/// Finds the target instance: --connect, --app, the project that contains the
/// working directory, or the only running editor.
InstanceDescriptor resolve_instance(const std::optional<std::string> &explicit_name = std::nullopt);

/// Connects to the resolved instance and sends one request.
json call_instance(const std::string &method, json params = nullptr,
                   const std::optional<std::string> &explicit_name = std::nullopt, int timeout_ms = -1);

/// Sends one IDL method with typed params. The reply stays JSON, so fields
/// that the IDL does not know about are still printed.
template <class M>
json call(const typename M::Params &params, const std::optional<std::string> &explicit_name = std::nullopt,
          int timeout_ms = -1) {
    return call_instance(M::name, json(params), explicit_name, timeout_ms);
}

// ---------------------------------------------------------------------------
// Batch recording (the recording transport of CommandsXo/xoCmdBatch.swift)

/// One request that a command would send.
struct RecordedRequest {
    std::string method;
    json params;
};

/// Thrown by call_instance() while a recorder is set, to stop the command
/// after its first request.
struct RequestRecorded {};

/// While `sink` is not null, call_instance() stores the request in it and
/// throws RequestRecorded instead of sending it. connect_instance() fails.
void set_request_recorder(std::optional<RecordedRequest> *sink);

/// Opens an authenticated client to the resolved instance.
void connect_instance(RpcClient &client, const std::optional<std::string> &explicit_name = std::nullopt);

} // namespace xo::cli
