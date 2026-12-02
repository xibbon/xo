// Rewrites unambiguous GDScript forms (`.5`, `Vector2.ZERO`, `Color("00a96b")`)
// into Godot `str_to_var` literals, and provides example literals for error
// messages. Port of XogotRemoteControlAPI/XoVariantLiteral.swift.
// No Godot dependency so CLI, extension, codemode, and unit tests share it.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace xo {

struct NormalizedVariantLiteral {
    /// Text to pass to `str_to_var`, or an HTML color (`#rrggbb[aa]`).
    std::string text;
    /// Rewrites performed, if any.
    std::vector<std::string> notes;
};

/// Rewrites GDScript-only forms to a Godot Variant literal. Text inside quotes
/// is preserved unchanged.
NormalizedVariantLiteral normalize_variant_literal(const std::string &raw);

/// Example literal for a Godot type name (for parse error messages).
std::optional<std::string> variant_example_for_type(const std::string &type_name);

} // namespace xo
