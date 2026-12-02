// Wire protocol constants and JSON-RPC 2.0 envelope helpers.
//
// Method names and parameter keys follow the Swift XogotRequest / XogotReply
// Codable types in 74xogot/Xogot/XpcApi so both tools share one schema.
#pragma once

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace xo {

using json = nlohmann::json;

constexpr int kProtocolVersion = 1;
// CMake sets XO_VERSION from project(VERSION) in CMakeLists.txt, the one
// place that holds the version.
#ifndef XO_VERSION
#define XO_VERSION "0.0.0-dev"
#endif
constexpr const char *kExtensionVersion = XO_VERSION;
constexpr std::uint32_t kMaxFrameSize = 64u * 1024u * 1024u;
/// The largest file that `file send/get` moves inline (in `content`). Base64
/// makes it 4/3 larger, and it must still fit in one frame.
constexpr std::uint64_t kMaxInlineFileSize = 32u * 1024u * 1024u;

/// The shortest text that reads back as the same double, as std::to_chars
/// writes it ("0.5", "1", "1e+21", "nan"). std::to_chars for double needs
/// macOS 13.3, so nlohmann's formatter does the work.
inline std::string shortest_double(double v) {
    if (std::isnan(v))
        return "nan";
    if (std::isinf(v))
        return v < 0 ? "-inf" : "inf";
    std::string s = json(v).dump();
    // nlohmann writes "1.0" for a value without a fraction; to_chars writes "1".
    if (s.size() > 2 && s.compare(s.size() - 2, 2, ".0") == 0)
        s.resize(s.size() - 2);
    return s;
}

namespace err {
#include "generated/xo_errors.inc"
} // namespace err

/// An error reply from the remote side, or a transport failure on this side.
class RpcError : public std::runtime_error {
public:
    RpcError(int code, const std::string &message, json data = nullptr, bool transport_error = false)
        : std::runtime_error(message), code_(code), data_(std::move(data)), transport_error_(transport_error) {}
    int code() const { return code_; }
    const json &data() const { return data_; }
    bool is_transport_error() const { return transport_error_; }

private:
    int code_;
    json data_;
    bool transport_error_ = false;
};

inline json make_request(std::int64_t id, const std::string &method, json params) {
    json r = {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
    if (!params.is_null())
        r["params"] = std::move(params);
    return r;
}

inline json make_notification(const std::string &method, json params) {
    json r = {{"jsonrpc", "2.0"}, {"method", method}};
    if (!params.is_null())
        r["params"] = std::move(params);
    return r;
}

inline json make_result(const json &id, json result) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

inline json make_error(const json &id, int code, const std::string &message, json data = nullptr) {
    json e = {{"code", code}, {"message", message}};
    if (!data.is_null())
        e["data"] = std::move(data);
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", std::move(e)}};
}

/// Removes null members recursively, so optional fields are left out the same
/// way Swift's JSONEncoder leaves out nil optionals.
inline json strip_nulls(const json &value) {
    if (value.is_object()) {
        json out = json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!it.value().is_null())
                out[it.key()] = strip_nulls(it.value());
        }
        return out;
    }
    if (value.is_array()) {
        json out = json::array();
        for (const auto &v : value)
            out.push_back(strip_nulls(v));
        return out;
    }
    return value;
}

} // namespace xo
