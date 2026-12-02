#include "variant_literal.hpp"

#include <cctype>
#include <map>

namespace xo {

namespace {

std::string trim_ws(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

const std::map<std::string, std::string> &named_constants() {
    static const std::map<std::string, std::string> table = {
        {"Vector2.ZERO", "Vector2(0, 0)"},
        {"Vector2.ONE", "Vector2(1, 1)"},
        {"Vector2.LEFT", "Vector2(-1, 0)"},
        {"Vector2.RIGHT", "Vector2(1, 0)"},
        {"Vector2.UP", "Vector2(0, -1)"},
        {"Vector2.DOWN", "Vector2(0, 1)"},
        {"Vector2i.ZERO", "Vector2i(0, 0)"},
        {"Vector2i.ONE", "Vector2i(1, 1)"},
        {"Vector2i.LEFT", "Vector2i(-1, 0)"},
        {"Vector2i.RIGHT", "Vector2i(1, 0)"},
        {"Vector2i.UP", "Vector2i(0, -1)"},
        {"Vector2i.DOWN", "Vector2i(0, 1)"},
        {"Vector3.ZERO", "Vector3(0, 0, 0)"},
        {"Vector3.ONE", "Vector3(1, 1, 1)"},
        {"Vector3.LEFT", "Vector3(-1, 0, 0)"},
        {"Vector3.RIGHT", "Vector3(1, 0, 0)"},
        {"Vector3.UP", "Vector3(0, 1, 0)"},
        {"Vector3.DOWN", "Vector3(0, -1, 0)"},
        {"Vector3.FORWARD", "Vector3(0, 0, -1)"},
        {"Vector3.BACK", "Vector3(0, 0, 1)"},
        {"Vector3.MODEL_LEFT", "Vector3(1, 0, 0)"},
        {"Vector3.MODEL_RIGHT", "Vector3(-1, 0, 0)"},
        {"Vector3.MODEL_TOP", "Vector3(0, 1, 0)"},
        {"Vector3.MODEL_BOTTOM", "Vector3(0, -1, 0)"},
        {"Vector3.MODEL_FRONT", "Vector3(0, 0, 1)"},
        {"Vector3.MODEL_REAR", "Vector3(0, 0, -1)"},
        {"Vector3i.ZERO", "Vector3i(0, 0, 0)"},
        {"Vector3i.ONE", "Vector3i(1, 1, 1)"},
        {"Vector3i.LEFT", "Vector3i(-1, 0, 0)"},
        {"Vector3i.RIGHT", "Vector3i(1, 0, 0)"},
        {"Vector3i.UP", "Vector3i(0, 1, 0)"},
        {"Vector3i.DOWN", "Vector3i(0, -1, 0)"},
        {"Vector3i.FORWARD", "Vector3i(0, 0, -1)"},
        {"Vector3i.BACK", "Vector3i(0, 0, 1)"},
        {"Vector3i.MODEL_LEFT", "Vector3i(1, 0, 0)"},
        {"Vector3i.MODEL_RIGHT", "Vector3i(-1, 0, 0)"},
        {"Vector3i.MODEL_TOP", "Vector3i(0, 1, 0)"},
        {"Vector3i.MODEL_BOTTOM", "Vector3i(0, -1, 0)"},
        {"Vector3i.MODEL_FRONT", "Vector3i(0, 0, 1)"},
        {"Vector3i.MODEL_REAR", "Vector3i(0, 0, -1)"},
        {"Vector4.ZERO", "Vector4(0, 0, 0, 0)"},
        {"Vector4.ONE", "Vector4(1, 1, 1, 1)"},
        {"Vector4i.ZERO", "Vector4i(0, 0, 0, 0)"},
        {"Vector4i.ONE", "Vector4i(1, 1, 1, 1)"},
        {"Color.WHITE", "Color(1, 1, 1, 1)"},
        {"Color.BLACK", "Color(0, 0, 0, 1)"},
        {"Color.TRANSPARENT", "Color(1, 1, 1, 0)"},
        {"Color.RED", "Color(1, 0, 0, 1)"},
        {"Color.GREEN", "Color(0, 1, 0, 1)"},
        {"Color.BLUE", "Color(0, 0, 1, 1)"},
        {"Color.YELLOW", "Color(1, 1, 0, 1)"},
        {"Color.CYAN", "Color(0, 1, 1, 1)"},
        {"Color.MAGENTA", "Color(1, 0, 1, 1)"},
        {"Transform2D.IDENTITY", "Transform2D(1, 0, 0, 1, 0, 0)"},
        {"Transform3D.IDENTITY", "Transform3D(1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0)"},
        {"Basis.IDENTITY", "Basis(1, 0, 0, 0, 1, 0, 0, 0, 1)"},
        {"Quaternion.IDENTITY", "Quaternion(0, 0, 0, 1)"},
    };
    return table;
}

std::optional<std::string> color_call_argument(const std::string &text) {
    static const char *const kPrefixes[] = {"Color.html(", "Color("};
    std::size_t prefix_len = 0;
    for (const char *p : kPrefixes) {
        const std::string ps(p);
        if (text.size() > ps.size() && text.rfind(ps, 0) == 0 && text.back() == ')') {
            prefix_len = ps.size();
            break;
        }
    }
    if (prefix_len == 0)
        return std::nullopt;
    const std::string inner = trim_ws(text.substr(prefix_len, text.size() - prefix_len - 1));
    if (inner.size() < 2)
        return std::nullopt;
    const char q = inner.front();
    if ((q != '"' && q != '\'') || inner.back() != q)
        return std::nullopt;
    const std::string value = inner.substr(1, inner.size() - 2);
    const std::string hex = (!value.empty() && value.front() == '#') ? value.substr(1) : value;
    if (hex.size() != 3 && hex.size() != 4 && hex.size() != 6 && hex.size() != 8)
        return std::nullopt;
    for (unsigned char c : hex) {
        if (!std::isxdigit(c))
            return std::nullopt;
    }
    return value;
}

std::string fix_leading_decimal_points(const std::string &text) {
    std::string out;
    out.reserve(text.size() + 4);
    char quote = '\0';
    char prev = '\0';
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (quote != '\0') {
            out.push_back(ch);
            if (ch == quote && prev != '\\')
                quote = '\0';
            prev = ch;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            quote = ch;
            out.push_back(ch);
            prev = ch;
            continue;
        }
        const bool next_is_digit = (i + 1 < text.size()) && std::isdigit(static_cast<unsigned char>(text[i + 1]));
        const bool starts_number =
            i == 0 || prev == '-' || prev == '+' || prev == '(' || prev == ',' || prev == ' ' || prev == '[';
        if (ch == '.' && next_is_digit && starts_number)
            out.push_back('0');
        out.push_back(ch);
        prev = ch;
    }
    return out;
}

} // namespace

NormalizedVariantLiteral normalize_variant_literal(const std::string &raw) {
    const std::string trimmed = trim_ws(raw);
    NormalizedVariantLiteral result;
    const auto &consts = named_constants();
    if (auto it = consts.find(trimmed); it != consts.end()) {
        result.text = it->second;
        result.notes.push_back(trimmed + " -> " + it->second);
        return result;
    }
    if (auto hex = color_call_argument(trimmed)) {
        const std::string html = (!hex->empty() && hex->front() == '#') ? *hex : "#" + *hex;
        result.text = html;
        result.notes.push_back(trimmed + " -> " + html);
        return result;
    }
    const std::string fixed = fix_leading_decimal_points(trimmed);
    if (fixed != trimmed)
        result.notes.push_back(trimmed + " -> " + fixed);
    result.text = fixed;
    return result;
}

std::optional<std::string> variant_example_for_type(const std::string &type_name) {
    static const std::map<std::string, std::string> examples = {
        {"bool", "true"},
        {"int", "12"},
        {"float", "0.5"},
        {"String", "\"text\""},
        {"StringName", "&\"name\""},
        {"NodePath", "^\"Path/To/Node\""},
        {"Vector2", "Vector2(0, 0)"},
        {"Vector2i", "Vector2i(0, 0)"},
        {"Vector3", "Vector3(0, 0, 0)"},
        {"Vector3i", "Vector3i(0, 0, 0)"},
        {"Vector4", "Vector4(0, 0, 0, 0)"},
        {"Rect2", "Rect2(0, 0, 100, 100)"},
        {"Rect2i", "Rect2i(0, 0, 100, 100)"},
        {"Color", "Color(0, 0.66, 0.42, 1) or #00a96b"},
        {"Array", "[1, 2, 3]"},
        {"Dictionary", "{\"key\": 1}"},
        {"PackedStringArray", "PackedStringArray(\"a\", \"b\")"},
        {"PackedVector2Array", "PackedVector2Array(0, 0, 10, 0)"},
        {"Transform2D", "Transform2D(1, 0, 0, 1, 0, 0)"},
        {"Quaternion", "Quaternion(0, 0, 0, 1)"},
    };
    if (auto it = examples.find(type_name); it != examples.end())
        return it->second;
    return std::nullopt;
}

} // namespace xo
