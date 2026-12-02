// Helpers between godot-cpp types and std / nlohmann types.
#pragma once

#include <string>

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/variant.hpp>

#include "protocol.hpp"

namespace xo {

inline std::string to_std(const godot::String &s) {
    godot::CharString cs = s.utf8();
    return std::string(cs.get_data(), static_cast<std::size_t>(cs.length()));
}

inline godot::String to_godot(const std::string &s) {
    return godot::String::utf8(s.c_str(), static_cast<int64_t>(s.size()));
}

/// True when the running engine has this method, so APIs added after 4.4
/// can be called by name without a hard dependency.
inline bool has_method(godot::Object *object, const char *method) {
    return object != nullptr && object->has_method(godot::StringName(method));
}

/// Reads a string parameter, or fails with InvalidParams when it is required.
inline std::string param_string(const json &params, const char *key, bool required = false,
                                const std::string &fallback = "") {
    if (params.is_object() && params.contains(key) && params[key].is_string())
        return params[key].get<std::string>();
    if (required)
        throw RpcError(err::InvalidParams, std::string("missing parameter '") + key + "'");
    return fallback;
}

inline bool param_bool(const json &params, const char *key, bool fallback = false) {
    if (params.is_object() && params.contains(key) && params[key].is_boolean())
        return params[key].get<bool>();
    return fallback;
}

} // namespace xo
