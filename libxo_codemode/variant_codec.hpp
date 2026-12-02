// Converts typed JSON/JS values into Godot Variant expression literals.
// Port of 74xogot's XoVariantAdapter.swift.
#pragma once

#include <string>

#include "protocol.hpp"

namespace xo::codemode {

/// Encodes `value` into a Godot Variant expression string.
/// `variant_type` may be empty (general Variant) or one of:
///   Float, Vector2, Vector2i, Vector3, Vector3i, Vector4, Vector4i,
///   Quaternion, Color, Basis.
/// Returns true on success with `out` populated; false on error with `error` set.
bool encode_variant_expression(const json &value, const std::string &variant_type, std::string &out,
                               std::string &error);

} // namespace xo::codemode
