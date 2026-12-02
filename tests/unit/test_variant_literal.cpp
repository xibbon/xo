// Variant literal normalization and type examples (port of XogotVariantLiteralTests).
#include <doctest.h>

#include "variant_literal.hpp"

using namespace xo;

TEST_CASE("variant literal: leading-dot floats are normalized") {
    CHECK(normalize_variant_literal(".5").text == "0.5");
    CHECK(normalize_variant_literal("-.25").text == "-0.25");
    CHECK(normalize_variant_literal("Vector2(.5, -.25)").text == "Vector2(0.5, -0.25)");
    CHECK(normalize_variant_literal("Color(.1, .2, .3, 1.0)").text == "Color(0.1, 0.2, 0.3, 1.0)");
    // Inside strings, dots stay untouched.
    CHECK(normalize_variant_literal("\".5\"").text == "\".5\"");
    CHECK(normalize_variant_literal("res://foo.bar").text == "res://foo.bar");
}

TEST_CASE("variant literal: GDScript type constants expand to constructors") {
    CHECK(normalize_variant_literal("Vector2.ZERO").text == "Vector2(0, 0)");
    CHECK(normalize_variant_literal("Vector2.ONE").text == "Vector2(1, 1)");
    CHECK(normalize_variant_literal("Vector2.UP").text == "Vector2(0, -1)");
    CHECK(normalize_variant_literal("Vector2i.RIGHT").text == "Vector2i(1, 0)");
    CHECK(normalize_variant_literal("Vector3.FORWARD").text == "Vector3(0, 0, -1)");
    CHECK(normalize_variant_literal("Vector3.BACK").text == "Vector3(0, 0, 1)");
    CHECK(normalize_variant_literal("Vector3i.ONE").text == "Vector3i(1, 1, 1)");
    CHECK(normalize_variant_literal("Vector4.ZERO").text == "Vector4(0, 0, 0, 0)");
    CHECK(normalize_variant_literal("Quaternion.IDENTITY").text == "Quaternion(0, 0, 0, 1)");
    CHECK(normalize_variant_literal("Basis.IDENTITY").text == "Basis(1, 0, 0, 0, 1, 0, 0, 0, 1)");
    CHECK(normalize_variant_literal("Transform2D.IDENTITY").text == "Transform2D(1, 0, 0, 1, 0, 0)");
    CHECK(normalize_variant_literal("Transform3D.IDENTITY").text == "Transform3D(1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0)");
    // Constants inside strings are never rewritten.
    CHECK(normalize_variant_literal("\"Vector2.ZERO\"").text == "\"Vector2.ZERO\"");
}

TEST_CASE("variant literal: Color hex constructors normalize") {
    CHECK(normalize_variant_literal("Color(\"#ff0000\")").text == "#ff0000");
    CHECK(normalize_variant_literal("Color(\"00ff0080\")").text == "#00ff0080");
    CHECK(normalize_variant_literal("Color('#f0a')").text == "#f0a");
    CHECK(normalize_variant_literal("Color.html(\"#123456\")").text == "#123456");
    CHECK(!normalize_variant_literal("Color(\"#ff0000\")").notes.empty());
}

TEST_CASE("variant literal: examples for common Godot types") {
    CHECK(variant_example_for_type("Vector2").has_value());
    CHECK(variant_example_for_type("Vector3").has_value());
    CHECK(variant_example_for_type("Color").has_value());
    CHECK(variant_example_for_type("Transform2D").has_value());
    CHECK(variant_example_for_type("Quaternion").has_value());
    CHECK(!variant_example_for_type("UnknownTypeName").has_value());
}
