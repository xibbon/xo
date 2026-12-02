#include "variant_codec.hpp"

#include <cmath>
#include <cctype>
#include <limits>
#include <string>
#include <vector>

namespace xo::codemode {

namespace {

bool is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

int hex_byte(char hi, char lo) {
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return 10 + (c - 'a');
        return 10 + (c - 'A');
    };
    return (val(hi) << 4) | val(lo);
}

bool is_all_whitespace(const std::string &s) {
    for (unsigned char c : s) {
        if (!std::isspace(c))
            return false;
    }
    return true;
}

bool format_number(const json &v, std::string &out, std::string &error) {
    if (v.is_number_integer()) {
        out = std::to_string(v.get<std::int64_t>());
        return true;
    }
    if (v.is_number_unsigned()) {
        out = std::to_string(v.get<std::uint64_t>());
        return true;
    }
    if (v.is_number_float()) {
        const double d = v.get<double>();
        if (!std::isfinite(d)) {
            error = "Variant numbers must be finite.";
            return false;
        }
        if (d == 0.0) {
            out = "0";
            return true;
        }
        if (std::trunc(d) == d && d >= -9007199254740992.0 && d <= 9007199254740992.0) {
            out = std::to_string(static_cast<std::int64_t>(d));
            return true;
        }
        out = shortest_double(d);
        return true;
    }
    error = "Expected a finite number.";
    return false;
}

int expected_array_length(const std::string &vtype) {
    if (vtype == "Vector2" || vtype == "Vector2i")
        return 2;
    if (vtype == "Vector3" || vtype == "Vector3i")
        return 3;
    if (vtype == "Vector4" || vtype == "Vector4i" || vtype == "Quaternion" || vtype == "Color")
        return 4;
    if (vtype == "Basis")
        return 9;
    return 0;
}

} // namespace

bool encode_variant_expression(const json &value, const std::string &variant_type, std::string &out,
                               std::string &error) {
    // Explicit { variant_expression: "..." } works for both typed and untyped Variants.
    if (value.is_object()) {
        if (value.size() == 1 && value.contains("variant_expression") && value["variant_expression"].is_string()) {
            const std::string expr = value["variant_expression"].get<std::string>();
            if (is_all_whitespace(expr)) {
                error = "variant_expression must not be empty.";
                return false;
            }
            out = expr;
            return true;
        }
        error = "Variant objects require only variant_expression with a string value.";
        return false;
    }

    if (value.is_null()) {
        out = "null";
        return true;
    }

    if (value.is_boolean()) {
        if (!variant_type.empty()) {
            error = variant_type + " cannot be a boolean; use an array or { variant_expression: \"...\" }.";
            return false;
        }
        out = value.get<bool>() ? "true" : "false";
        return true;
    }

    if (value.is_number()) {
        if (!variant_type.empty() && variant_type != "Float") {
            error = variant_type + " requires an array of numbers or { variant_expression: \"...\" }.";
            return false;
        }
        return format_number(value, out, error);
    }

    if (value.is_string()) {
        const std::string s = value.get<std::string>();
        if (variant_type == "Color") {
            if (!s.empty() && s[0] == '#') {
                const bool ok_len = (s.size() == 7 || s.size() == 9);
                bool ok_hex = ok_len;
                for (std::size_t i = 1; ok_hex && i < s.size(); ++i)
                    ok_hex = is_hex_digit(s[i]);
                if (!ok_hex) {
                    error = "Color strings require #rrggbb or #rrggbbaa.";
                    return false;
                }
                std::vector<std::string> comps;
                for (std::size_t i = 1; i < s.size(); i += 2) {
                    const int byte = hex_byte(s[i], s[i + 1]);
                    comps.push_back(shortest_double(static_cast<double>(byte) / 255.0));
                }
                if (comps.size() == 3)
                    comps.push_back("1");
                out = "Color(" + comps[0] + ", " + comps[1] + ", " + comps[2] + ", " + comps[3] + ")";
                return true;
            }
            error = "Color strings require #rrggbb or #rrggbbaa (or use [r, g, b, a] or { variant_expression }).";
            return false;
        }
        if (!variant_type.empty()) {
            error = variant_type + " cannot be a bare string; use a numeric array or { variant_expression: \"...\" }.";
            return false;
        }
        // JSON string encoding matches Godot string literal escaping.
        out = value.dump();
        return true;
    }

    if (value.is_array()) {
        if (!variant_type.empty()) {
            const int expected = expected_array_length(variant_type);
            if (expected == 0) {
                error = variant_type + " does not accept an array; pass a finite number or { variant_expression }.";
                return false;
            }
            const std::size_t n = value.size();
            const bool count_ok =
                (static_cast<int>(n) == expected) || (variant_type == "Color" && n == 3);
            if (!count_ok) {
                error = variant_type + " requires " + std::to_string(expected) + " finite numbers.";
                return false;
            }
            const bool require_int = !variant_type.empty() && variant_type.back() == 'i';
            std::vector<std::string> comps;
            comps.reserve(n + 1);
            for (const auto &el : value) {
                if (!el.is_number() || el.is_boolean()) {
                    error = variant_type + " requires finite numbers.";
                    return false;
                }
                if (el.is_number_float()) {
                    const double d = el.get<double>();
                    if (!std::isfinite(d)) {
                        error = variant_type + " requires finite numbers.";
                        return false;
                    }
                    if (require_int && std::trunc(d) != d) {
                        error = variant_type + " requires integer components.";
                        return false;
                    }
                }
                std::string formatted;
                if (!format_number(el, formatted, error))
                    return false;
                comps.push_back(std::move(formatted));
            }
            if (variant_type == "Color" && comps.size() == 3)
                comps.push_back("1");
            if (variant_type == "Basis") {
                out = "Basis(Vector3(" + comps[0] + ", " + comps[1] + ", " + comps[2] + "), Vector3(" + comps[3] +
                      ", " + comps[4] + ", " + comps[5] + "), Vector3(" + comps[6] + ", " + comps[7] + ", " +
                      comps[8] + "))";
                return true;
            }
            out = variant_type + "(";
            for (std::size_t i = 0; i < comps.size(); ++i) {
                if (i > 0)
                    out += ", ";
                out += comps[i];
            }
            out += ")";
            return true;
        }
        // General array Variant.
        out = "[";
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (i > 0)
                out += ", ";
            std::string elem;
            if (!encode_variant_expression(value[i], "", elem, error))
                return false;
            out += elem;
        }
        out += "]";
        return true;
    }

    error = "Unsupported Variant value.";
    return false;
}

} // namespace xo::codemode
