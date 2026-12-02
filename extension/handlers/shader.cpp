// shader and visual-shader requests (port of Xogot/Mac/XogotRemoteControl+Shader.swift
// and Xogot/Mac/XogotRemoteControl+VisualShader.swift).
//
// `shaderCreate` and `shaderPatch` validate the new text before writing; on
// errors the file on disk is untouched.
// `visualShaderEdit` applies operations to a deep copy first, compiles the
// generated shader code, and only touches the live resource and file when all
// operations succeed and the code validates.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_include.hpp>
#include <godot_cpp/classes/visual_shader.hpp>
#include <godot_cpp/classes/visual_shader_node.hpp>

#include "../editor_util.hpp"
#include "../log_capture.hpp"
#include "../resource_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;
namespace fs = std::filesystem;

namespace xo {

namespace {

constexpr std::size_t kMaxShaderCodeBytes = 512 * 1024;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool ends_with(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string shader_source_kind(const std::string &path) {
    return ends_with(lower(path), ".gdshaderinc") ? "include" : "shader";
}

std::string validated_shader_path(const std::string &raw) {
    const std::string p = res_path(raw);
    if (p.rfind("res://", 0) == 0) {
        ensure_inside_project(p);
    } else {
        const String simplified = to_godot(p).simplify_path();
        if (!simplified.begins_with("user://") || simplified.contains("/../") || simplified.ends_with("/.."))
            fail("Path must be inside res:// or user://: " + p);
    }
    return p;
}

// ---------------------------------------------------------------------------
// Text helpers

bool is_known_shader_type(const std::string &t) {
    return t == "spatial" || t == "canvas_item" || t == "particles" || t == "sky" || t == "fog";
}

std::string shader_template(const std::string &kind, const std::string &shader_type) {
    if (kind == "include")
        return "// Shader include.\n";
    if (!is_known_shader_type(shader_type)) {
        fail("Unknown shader_type '" + shader_type +
             "' (expected spatial, canvas_item, particles, sky, or fog).");
    }
    if (shader_type == "canvas_item")
        return "shader_type canvas_item;\n\nvoid fragment() {\n\tCOLOR = texture(TEXTURE, UV);\n}\n";
    if (shader_type == "particles")
        return "shader_type particles;\n\nvoid start() {\n}\n\nvoid process() {\n}\n";
    if (shader_type == "sky")
        return "shader_type sky;\n\nvoid sky() {\n\tCOLOR = vec3(0.4, 0.6, 0.9);\n}\n";
    if (shader_type == "fog")
        return "shader_type fog;\n\nvoid fog() {\n\tDENSITY = 0.1;\n}\n";
    return "shader_type spatial;\n\nvoid fragment() {\n\tALBEDO = vec3(1.0);\n}\n";
}

std::int64_t shader_line_count(const std::string &code) {
    if (code.empty())
        return 0;
    std::int64_t count = 1;
    for (char c : code) {
        if (c == '\n')
            ++count;
    }
    if (code.back() == '\n')
        --count;
    return count;
}

/// Splits `code` into lines with `//` comments outside string literals stripped and whitespace trimmed.
std::vector<std::string> shader_code_lines(const std::string &code) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= code.size()) {
        const std::size_t nl = code.find('\n', start);
        std::string line = (nl == std::string::npos) ? code.substr(start) : code.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        char quote = '\0';
        std::size_t comment = std::string::npos;
        for (std::size_t i = 0; i + 1 < line.size(); ++i) {
            const char c = line[i];
            if (quote != '\0') {
                if (c == '\\') {
                    ++i;
                    continue;
                }
                if (c == quote)
                    quote = '\0';
                continue;
            }
            if (c == '"' || c == '\'') {
                quote = c;
                continue;
            }
            if (c == '/' && line[i + 1] == '/') {
                comment = i;
                break;
            }
        }
        if (comment != std::string::npos)
            line.resize(comment);
        lines.push_back(trim(line));
        if (nl == std::string::npos)
            break;
        start = nl + 1;
    }
    return lines;
}

std::optional<std::string> shader_type_declaration(const std::string &code) {
    for (const auto &line : shader_code_lines(code)) {
        if (line.rfind("shader_type", 0) != 0)
            continue;
        if (line.size() > 11 && !std::isspace(static_cast<unsigned char>(line[11])))
            continue;
        std::string rest = line.substr(11);
        const std::size_t semi = rest.find(';');
        if (semi != std::string::npos)
            rest.resize(semi);
        const std::string value = trim(rest);
        if (!value.empty())
            return value;
    }
    return std::nullopt;
}

std::vector<std::string> shader_render_modes(const std::string &code) {
    std::vector<std::string> modes;
    for (const auto &line : shader_code_lines(code)) {
        if (line.rfind("render_mode", 0) != 0)
            continue;
        if (line.size() > 11 && !std::isspace(static_cast<unsigned char>(line[11])))
            continue;
        std::string rest = line.substr(11);
        const std::size_t semi = rest.find(';');
        if (semi != std::string::npos)
            rest.resize(semi);
        std::stringstream ss(rest);
        std::string part;
        while (std::getline(ss, part, ',')) {
            const std::string t = trim(part);
            if (!t.empty())
                modes.push_back(t);
        }
    }
    return modes;
}

struct IncludeRef {
    std::string path;
    std::int64_t line = 0;
};

std::vector<IncludeRef> shader_include_refs(const std::string &code) {
    std::vector<IncludeRef> out;
    const auto lines = shader_code_lines(code);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto &line = lines[i];
        if (line.rfind("#include", 0) != 0)
            continue;
        const std::size_t q1 = line.find('"');
        if (q1 == std::string::npos)
            continue;
        const std::size_t q2 = line.find('"', q1 + 1);
        if (q2 == std::string::npos)
            continue;
        out.push_back({line.substr(q1 + 1, q2 - q1 - 1), static_cast<std::int64_t>(i + 1)});
    }
    return out;
}

std::vector<std::string> shader_includes(const std::string &code) {
    std::vector<std::string> out;
    for (const auto &inc : shader_include_refs(code))
        out.push_back(inc.path);
    return out;
}

std::string resolve_include_path(const std::string &inc, const std::optional<std::string> &base_path) {
    if (inc.rfind("res://", 0) == 0 || inc.rfind("user://", 0) == 0)
        return to_std(to_godot(inc).simplify_path());
    if (base_path && !base_path->empty()) {
        const String dir = to_godot(*base_path).get_base_dir();
        return to_std(dir.path_join(to_godot(inc)).simplify_path());
    }
    return res_path(inc);
}

// ---------------------------------------------------------------------------
// Validation & uniform introspection

struct ShaderCheck {
    bool valid = false;
    std::optional<std::string> shader_type;
    std::vector<proto::ScriptDiagnostic> diagnostics;
    std::vector<proto::ShaderUniform> uniforms;
};

std::vector<proto::ShaderUniform> extract_uniforms(const Ref<Shader> &shader) {
    std::vector<proto::ShaderUniform> uniforms;
    const Array list = shader->get_shader_uniform_list(false);
    for (int64_t i = 0; i < list.size(); ++i) {
        if (list[i].get_type() != Variant::DICTIONARY)
            continue;
        const Dictionary entry = list[i];
        const std::string name = to_std(String(entry.get("name", "")));
        if (name.empty())
            continue;
        const int64_t raw_type = entry.get("type", 0);
        std::string type_name = "Variant";
        if (raw_type > Variant::NIL && raw_type < Variant::VARIANT_MAX)
            type_name = to_std(Variant::get_type_name(static_cast<Variant::Type>(raw_type)));
        proto::ShaderUniform u;
        u.name = name;
        u.type = type_name;
        u.hint = static_cast<std::int64_t>(entry.get("hint", 0));
        u.hint_string = to_std(String(entry.get("hint_string", "")));
        uniforms.push_back(std::move(u));
    }
    return uniforms;
}

std::vector<proto::ShaderUniform> shader_uniforms(const std::string &code, const std::optional<std::string> &base_path) {
    LogCapture &log = LogCapture::get();
    log.drain();
    const std::uint64_t log_mark = log.next_seq();
    Ref<Shader> shader;
    shader.instantiate();
    if (base_path && !base_path->empty())
        shader->set_path_cache(to_godot(*base_path));
    shader->set_code(to_godot(code));
    auto out = extract_uniforms(shader);
    if (log.available()) {
        log.drain();
        log.remove_since(log_mark);
    }
    return out;
}

proto::ScriptDiagnostic diagnostic_from_shader_log(const LogEntry &entry) {
    proto::ScriptDiagnostic d;
    d.severity = (entry.source == "warning") ? "warning" : "error";
    const std::string &full = entry.text;
    const std::size_t at = full.find("\n   at: ");
    std::string text = (at != std::string::npos) ? full.substr(0, at) : full;
    // Read the "at: <file>:<line>" location first so numbers in the message text
    // (such as "(1)" or ":3") do not shadow the real compiler line.
    if (at != std::string::npos) {
        // Godot shader errors look like "at: res://foo.gdshader:12 @ ..." or "at:  (:12)".
        // Skip C++ source locations like "shader_language.cpp:1234".
        const std::string where = full.substr(at + 8);
        static const std::regex kAtLineRe(R"(([^:\s()]*):(\d+))");
        for (std::sregex_iterator it(where.begin(), where.end(), kAtLineRe), end; it != end; ++it) {
            const std::string file = lower((*it)[1].str());
            if (ends_with(file, ".cpp") || ends_with(file, ".hpp") || ends_with(file, ".h") ||
                ends_with(file, ".c")) {
                continue;
            }
            d.line = std::atoll((*it)[2].str().c_str());
            break;
        }
    }
    if (d.line == 0) {
        static const std::regex kLineRe(R"((?:(?:line\s+|:)(\d+)(?::|\b))|(?:\((\d+)\)))", std::regex::icase);
        std::smatch m;
        if (std::regex_search(text, m, kLineRe)) {
            const std::string num = m[1].matched ? m[1].str() : m[2].str();
            d.line = std::atoll(num.c_str());
        }
    }
    d.message = trim(text);
    return d;
}

/// Validates shader or include text on a fresh uncached resource.
/// Captures engine compiler errors/warnings from LogCapture (4.5+) or the
/// Output panel (4.4), removes expected validation errors from LogCapture so
/// editorState error counts stay clean, and adds deterministic checks for
/// shader_type and #include existence.
ShaderCheck check_shader(const std::string &code, const std::string &kind, const std::optional<std::string> &base_path) {
    ShaderCheck out;
    if (kind == "shader")
        out.shader_type = shader_type_declaration(code);

    // Check #include targets exist before invoking engine compilation.
    for (const auto &inc : shader_include_refs(code)) {
        const std::string resolved = resolve_include_path(inc.path, base_path);
        if (!FileAccess::file_exists(to_godot(resolved))) {
            proto::ScriptDiagnostic d;
            d.severity = "error";
            d.line = inc.line;
            d.message = "Shader include file not found: " + inc.path + " (resolved: " + resolved + ")";
            out.diagnostics.push_back(std::move(d));
        }
    }

    if (kind == "shader") {
        if (!out.shader_type) {
            proto::ScriptDiagnostic d;
            d.severity = "error";
            d.line = 1;
            d.message = "Missing shader_type declaration (expected spatial, canvas_item, particles, sky, or fog).";
            out.diagnostics.push_back(std::move(d));
        } else if (!is_known_shader_type(*out.shader_type)) {
            proto::ScriptDiagnostic d;
            d.severity = "error";
            d.line = 1;
            d.message = "Unknown shader_type '" + *out.shader_type +
                        "' (expected spatial, canvas_item, particles, sky, or fog).";
            out.diagnostics.push_back(std::move(d));
        }
    }

    LogCapture &log = LogCapture::get();
    log.drain();
    const std::uint64_t log_mark = log.next_seq();
    const std::uint64_t out_mark = output_log_mark();

    Ref<Shader> shader;
    if (kind == "include") {
        Ref<ShaderInclude> include;
        include.instantiate();
        if (base_path && !base_path->empty())
            include->set_path_cache(to_godot(*base_path));
        include->set_code(to_godot(code));
    } else {
        shader.instantiate();
        if (base_path && !base_path->empty())
            shader->set_path_cache(to_godot(*base_path));
        shader->set_code(to_godot(code));
        // Calling get_shader_uniform_list triggers ShaderLanguage compilation in Godot.
        out.uniforms = extract_uniforms(shader);
    }

    const auto entries = output_log_since(out_mark);
    if (log.available()) {
        log.drain();
        log.remove_since(log_mark);
    }
    for (const auto &e : entries) {
        if (e.source == "shader" || e.source == "error" || e.source == "warning") {
            auto diag = diagnostic_from_shader_log(e);
            if (!diag.message.empty())
                out.diagnostics.push_back(std::move(diag));
        }
    }

    out.valid = std::none_of(out.diagnostics.begin(), out.diagnostics.end(),
                             [](const proto::ScriptDiagnostic &d) { return d.severity == "error"; });
    if (!out.valid)
        out.uniforms.clear();
    return out;
}

ShaderCheck require_valid_shader(const std::string &code, const std::string &kind, const std::string &base_path) {
    ShaderCheck check = check_shader(code, kind, base_path);
    if (check.valid)
        return check;
    std::string msg = "The shader has errors; " + base_path + " was not changed.";
    for (const auto &d : check.diagnostics) {
        if (d.severity == "error")
            msg += "\n  line " + std::to_string(d.line) + ": " + d.message;
    }
    fail(msg);
}

// ---------------------------------------------------------------------------
// Writing shader files

void staged_write(const std::string &bytes, const std::string &resolved_path) {
    const fs::path target = fs::u8path(resolved_path);
    std::error_code ec;
    if (!target.parent_path().empty()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec)
            fail("Could not create directory " + target.parent_path().u8string() + ": " + ec.message());
    }
    const fs::path staging = target.parent_path() / ("." + target.filename().u8string() + ".xo-staging");
    {
        std::ofstream out(staging, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) {
            fs::remove(staging, ec);
            fail("Could not write " + resolved_path);
        }
    }
    fs::rename(staging, target, ec);
    if (ec) {
        // Fallback when rename cannot replace an existing file on Windows.
        fs::copy_file(staging, target, fs::copy_options::overwrite_existing, ec);
        std::error_code rm_ec;
        fs::remove(staging, rm_ec);
        if (ec)
            fail("Could not write " + resolved_path + ": " + ec.message());
    }
}

void write_shader_source(const std::string &code, const std::string &path) {
    staged_write(code, global_path(path));
    if (ResourceLoader::get_singleton()->has_cached(to_godot(path))) {
        Ref<Resource> cached = ResourceLoader::get_singleton()->load(to_godot(path));
        if (auto *shader = Object::cast_to<Shader>(cached.ptr())) {
            if (shader->get_code() != to_godot(code))
                shader->set_code(to_godot(code));
        } else if (auto *inc = Object::cast_to<ShaderInclude>(cached.ptr())) {
            if (inc->get_code() != to_godot(code))
                inc->set_code(to_godot(code));
        }
    }
    res::notify_file_changed(path);
}

// ---------------------------------------------------------------------------
// Shader handlers

proto::ShaderWriteResult shader_create(const proto::ShaderCreateRequest &req) {
    const std::string path = validated_shader_path(req.path);
    const std::string kind = shader_source_kind(path);
    const bool exists = FileAccess::file_exists(to_godot(path));
    if (exists && !req.overwrite)
        fail("A file already exists at " + path + "; use --overwrite to replace it");
    const std::string code = req.code ? *req.code : shader_template(kind, req.shader_type.value_or("spatial"));
    if (code.size() > kMaxShaderCodeBytes) {
        fail("The shader is " + std::to_string(code.size()) + " bytes; the limit is " +
             std::to_string(kMaxShaderCodeBytes) + " bytes");
    }
    const ShaderCheck check = require_valid_shader(code, kind, path);
    write_shader_source(code, path);

    proto::ShaderWriteResult r;
    r.path = path;
    r.resolved_path = global_path(path);
    r.source_kind = kind;
    r.shader_type = check.shader_type;
    r.byte_count = static_cast<std::int64_t>(code.size());
    r.overwritten = exists;
    r.diagnostics = check.diagnostics;
    r.uniforms = check.uniforms;
    r.undoable = false;
    return r;
}

proto::ShaderWriteResult shader_patch(const proto::ShaderPatchRequest &req) {
    const std::string path = validated_shader_path(req.path);
    const std::string kind = shader_source_kind(path);
    if (req.old_text.empty())
        fail("oldText may not be empty");
    if (!FileAccess::file_exists(to_godot(path)))
        fail("Shader not found: " + path);
    const std::string original = read_text_file(path);

    std::size_t matches = 0;
    for (std::size_t pos = original.find(req.old_text); pos != std::string::npos;
         pos = original.find(req.old_text, pos + req.old_text.size())) {
        ++matches;
    }
    if (matches == 0)
        fail("Could not find the requested text in " + path);
    if (!req.replace_all && matches > 1) {
        fail("The requested text appears " + std::to_string(matches) + " times in " + path +
             "; use --replace-all to replace every occurrence");
    }

    std::string updated;
    std::size_t start = 0;
    std::int64_t replacements = 0;
    for (std::size_t pos = original.find(req.old_text); pos != std::string::npos && (req.replace_all || replacements == 0);
         pos = original.find(req.old_text, start)) {
        updated += original.substr(start, pos - start) + req.new_text;
        start = pos + req.old_text.size();
        ++replacements;
    }
    updated += original.substr(start);

    if (updated.size() > kMaxShaderCodeBytes) {
        fail("The patched shader is " + std::to_string(updated.size()) + " bytes; the limit is " +
             std::to_string(kMaxShaderCodeBytes) + " bytes");
    }
    const ShaderCheck check = require_valid_shader(updated, kind, path);
    write_shader_source(updated, path);

    proto::ShaderWriteResult r;
    r.path = path;
    r.resolved_path = global_path(path);
    r.source_kind = kind;
    r.shader_type = check.shader_type;
    r.byte_count = static_cast<std::int64_t>(updated.size());
    r.overwritten = true;
    r.replacements = replacements;
    r.diagnostics = check.diagnostics;
    r.uniforms = check.uniforms;
    r.undoable = false;
    return r;
}

proto::ShaderInfoResult shader_get(const proto::ShaderGetRequest &req) {
    const std::string path = validated_shader_path(req.path);
    if (!FileAccess::file_exists(to_godot(path)))
        fail("Shader not found: " + path);
    const std::string code = read_text_file(path);
    const std::string kind = shader_source_kind(path);

    proto::ShaderInfoResult r;
    r.path = path;
    r.source_kind = kind;
    r.shader_type = shader_type_declaration(code);
    r.code = code;
    r.line_count = shader_line_count(code);
    r.byte_count = static_cast<std::int64_t>(code.size());
    if (kind == "shader")
        r.uniforms = shader_uniforms(code, path);
    r.render_modes = shader_render_modes(code);
    r.includes = shader_includes(code);
    return r;
}

proto::ShaderValidateResult shader_validate(const proto::ShaderValidateRequest &req) {
    std::string code;
    std::optional<std::string> path;
    std::optional<std::string> base_path;
    if (req.path && !trim(*req.path).empty()) {
        const std::string validated = validated_shader_path(*req.path);
        if (!FileAccess::file_exists(to_godot(validated)))
            fail("Shader not found: " + validated);
        code = read_text_file(validated);
        path = validated;
        base_path = validated;
    } else if (req.code) {
        code = *req.code;
    } else {
        fail("Provide either path or code");
    }
    if (req.base_path && !trim(*req.base_path).empty())
        base_path = validated_shader_path(*req.base_path);
    const std::string kind = req.kind ? *req.kind : (path ? shader_source_kind(*path) : std::string("shader"));
    if (kind != "shader" && kind != "include")
        fail("Unknown shader kind '" + kind + "'; use shader or include");
    const ShaderCheck check = check_shader(code, kind, base_path);

    proto::ShaderValidateResult r;
    r.valid = check.valid;
    r.source_kind = kind;
    r.shader_type = check.shader_type;
    r.path = path;
    r.diagnostics = check.diagnostics;
    r.uniforms = check.uniforms;
    return r;
}

// ---------------------------------------------------------------------------
// VisualShader helpers

struct StageEntry {
    const char *name;
    VisualShader::Type type;
};

constexpr StageEntry kVisualShaderStages[] = {
    {"vertex", VisualShader::TYPE_VERTEX},
    {"fragment", VisualShader::TYPE_FRAGMENT},
    {"light", VisualShader::TYPE_LIGHT},
    {"start", VisualShader::TYPE_START},
    {"process", VisualShader::TYPE_PROCESS},
    {"collide", VisualShader::TYPE_COLLIDE},
    {"start_custom", VisualShader::TYPE_START_CUSTOM},
    {"process_custom", VisualShader::TYPE_PROCESS_CUSTOM},
    {"sky", VisualShader::TYPE_SKY},
    {"fog", VisualShader::TYPE_FOG},
};

struct ModeEntry {
    const char *name;
    Shader::Mode mode;
};

constexpr ModeEntry kVisualShaderModes[] = {
    {"spatial", Shader::MODE_SPATIAL},
    {"canvas_item", Shader::MODE_CANVAS_ITEM},
    {"particles", Shader::MODE_PARTICLES},
    {"sky", Shader::MODE_SKY},
    {"fog", Shader::MODE_FOG},
};

const char *kVaryingModes[] = {"vertex_to_frag_light", "frag_to_light"};
const char *kVaryingTypes[] = {"float", "int", "uint", "vector_2d", "vector_3d", "vector_4d", "boolean", "transform"};

Shader::Mode parse_visual_shader_mode(const std::string &name) {
    for (const auto &m : kVisualShaderModes) {
        if (name == m.name)
            return m.mode;
    }
    fail("Unknown mode '" + name + "'");
}

std::string visual_shader_mode_name(Shader::Mode mode) {
    for (const auto &m : kVisualShaderModes) {
        if (m.mode == mode)
            return m.name;
    }
    return "spatial";
}

VisualShader::Type parse_visual_shader_stage(const std::optional<std::string> &name) {
    const std::string s = name ? *name : std::string("fragment");
    for (const auto &entry : kVisualShaderStages) {
        if (s == entry.name)
            return entry.type;
    }
    fail("Unknown stage '" + s + "'");
}

std::string visual_shader_stage_name(VisualShader::Type stage) {
    for (const auto &entry : kVisualShaderStages) {
        if (entry.type == stage)
            return entry.name;
    }
    return "";
}

int32_t visual_shader_port(const std::optional<std::int64_t> &port, const std::string &label) {
    const std::int64_t value = port.value_or(0);
    if (value < 0 || value > std::numeric_limits<int32_t>::max())
        fail(label + ": port " + std::to_string(value) + " is out of range");
    return static_cast<int32_t>(value);
}

Ref<VisualShader> load_visual_shader(const std::string &path) {
    Ref<Resource> resource = res::load_resource(path);
    auto *vs = Object::cast_to<VisualShader>(resource.ptr());
    if (vs == nullptr)
        fail(path + " is a " + to_std(resource->get_class()) + ", not a VisualShader");
    return Ref<VisualShader>(vs);
}

void apply_node_properties(const std::map<std::string, std::string> &properties, Object *node) {
    const auto infos = res::property_infos(node, false);
    std::vector<std::pair<std::string, Variant>> values;
    for (const auto &[raw_name, raw_value] : properties) {
        const std::string name = trim(raw_name);
        if (name.empty())
            fail("Resource property name may not be empty");
        auto it = std::find_if(infos.begin(), infos.end(),
                               [&](const Dictionary &d) { return to_std(String(d["name"])) == name; });
        if (it == infos.end())
            fail("Unknown resource property '" + name + "'");
        const int64_t type = (*it)["type"];
        Variant parsed;
        if (type == Variant::OBJECT) {
            const std::string trimmed = trim(raw_value);
            if (trimmed == "null" || trimmed == "nil" || trimmed.empty()) {
                parsed = Variant();
            } else {
                Ref<Resource> r = res::load_resource(res_path(trimmed));
                res::check_resource_fits(r, *it, name);
                parsed = Variant(r);
            }
        } else {
            parsed = parse_variant(raw_value, name, res::user_visible_type(*it));
            res::check_assignable(parsed, node->get(to_godot(name)), name, node);
        }
        values.emplace_back(name, std::move(parsed));
    }
    for (const auto &[name, val] : values)
        node->set(to_godot(name), val);
}

std::map<std::string, std::int64_t> apply_visual_shader_operations(const std::vector<proto::VisualShaderOperation> &ops,
                                                                   const Ref<VisualShader> &shader) {
    std::map<std::string, std::int64_t> aliases;
    auto *classdb = ClassDBSingleton::get_singleton();

    auto resolve = [&](const std::optional<std::string> &reference, VisualShader::Type stage,
                       const std::string &label) -> int32_t {
        const std::string text = reference.value_or("");
        int32_t id = -1;
        auto ait = aliases.find(text);
        if (ait != aliases.end()) {
            id = static_cast<int32_t>(ait->second);
        } else {
            char *end = nullptr;
            const long long parsed = std::strtoll(text.c_str(), &end, 10);
            if (text.empty() || end == text.c_str() || *end != '\0' || parsed < std::numeric_limits<int32_t>::min() ||
                parsed > std::numeric_limits<int32_t>::max()) {
                fail(label + ": '" + text + "' is not a node id or an alias from an earlier add_node");
            }
            id = static_cast<int32_t>(parsed);
        }
        if (shader->get_node(stage, id).is_null())
            fail(label + ": the " + visual_shader_stage_name(stage) + " stage has no node " + std::to_string(id));
        return id;
    };

    for (std::size_t i = 0; i < ops.size(); ++i) {
        const auto &op = ops[i];
        const std::string label = "operation " + std::to_string(i) + " (" + op.op + ")";
        const VisualShader::Type stage = parse_visual_shader_stage(op.stage);

        if (op.op == "add_node") {
            const std::string type_name = op.type.value_or("");
            const StringName cls = to_godot(type_name);
            if (!classdb->class_exists(cls) || !classdb->is_parent_class(cls, StringName("VisualShaderNode")) ||
                !classdb->can_instantiate(cls)) {
                fail(label + ": '" + type_name +
                     "' is not an instantiable VisualShaderNode class; see `xo material visual-shader node-types`");
            }
            Variant inst = classdb->instantiate(cls);
            auto *raw_node = Object::cast_to<VisualShaderNode>(static_cast<Object *>(inst));
            if (raw_node == nullptr)
                fail(label + ": could not instantiate '" + type_name + "'");
            Ref<VisualShaderNode> node(raw_node);

            if (op.properties && !op.properties->empty()) {
                try {
                    apply_node_properties(*op.properties, node.ptr());
                } catch (const std::exception &e) {
                    fail(label + ": " + e.what());
                }
            }

            int32_t id = 0;
            if (op.id) {
                if (*op.id < std::numeric_limits<int32_t>::min() || *op.id > std::numeric_limits<int32_t>::max())
                    fail(label + ": node id " + std::to_string(*op.id) + " is out of range");
                id = static_cast<int32_t>(*op.id);
            } else {
                id = shader->get_valid_node_id(stage);
            }
            if (id < 2 || shader->get_node(stage, id).is_valid()) {
                fail(label + ": node id " + std::to_string(id) +
                     " is in use or reserved; ids 0 and 1 belong to the output node");
            }

            Vector2 pos(static_cast<float>(id) * 40.0f, static_cast<float>(id) * 20.0f);
            if (op.position) {
                if (op.position->size() != 2)
                    fail(label + ": position must have 2 elements [x, y]");
                pos = Vector2(static_cast<float>((*op.position)[0]), static_cast<float>((*op.position)[1]));
            }
            shader->add_node(stage, node, pos, id);
            if (op.alias && !op.alias->empty())
                aliases[*op.alias] = id;
        } else if (op.op == "remove_node") {
            const int32_t id = resolve(op.node, stage, label);
            if (id == VisualShader::NODE_ID_OUTPUT)
                fail(label + ": the output node cannot be removed");
            shader->remove_node(stage, id);
        } else if (op.op == "set_property") {
            const int32_t id = resolve(op.node, stage, label);
            Ref<VisualShaderNode> node = shader->get_node(stage, id);
            if (node.is_null())
                fail(label + ": node " + std::to_string(id) + " is missing");
            if (op.properties) {
                try {
                    apply_node_properties(*op.properties, node.ptr());
                } catch (const std::exception &e) {
                    fail(label + ": " + e.what());
                }
            }
        } else if (op.op == "set_position") {
            const int32_t id = resolve(op.node, stage, label);
            if (!op.position || op.position->size() != 2)
                fail(label + ": position must have 2 elements [x, y]");
            shader->set_node_position(
                stage, id, Vector2(static_cast<float>((*op.position)[0]), static_cast<float>((*op.position)[1])));
        } else if (op.op == "connect") {
            const int32_t from = resolve(op.from, stage, label);
            const int32_t to = resolve(op.to, stage, label);
            const int32_t from_port = visual_shader_port(op.from_port, label);
            const int32_t to_port = visual_shader_port(op.to_port, label);
            if (!shader->can_connect_nodes(stage, from, from_port, to, to_port)) {
                fail(label + ": cannot connect " + std::to_string(from) + ":" + std::to_string(from_port) + " to " +
                     std::to_string(to) + ":" + std::to_string(to_port) +
                     ". Check that both ports exist, that the port types are compatible, that the input is free, and "
                     "that the link does not make a loop.");
            }
            const Error err = shader->connect_nodes(stage, from, from_port, to, to_port);
            if (err != OK)
                fail(label + ": Godot refused the connection (error " + std::to_string(static_cast<int>(err)) + ")");
        } else if (op.op == "disconnect") {
            const int32_t from = resolve(op.from, stage, label);
            const int32_t to = resolve(op.to, stage, label);
            const int32_t from_port = visual_shader_port(op.from_port, label);
            const int32_t to_port = visual_shader_port(op.to_port, label);
            if (!shader->is_node_connection(stage, from, from_port, to, to_port)) {
                fail(label + ": " + std::to_string(from) + ":" + std::to_string(from_port) + " is not connected to " +
                     std::to_string(to) + ":" + std::to_string(to_port));
            }
            shader->disconnect_nodes(stage, from, from_port, to, to_port);
        } else if (op.op == "add_varying") {
            const std::string name = op.name.value_or("");
            if (name.empty())
                fail(label + ": varying name may not be empty");
            if (shader->has_varying(to_godot(name)))
                fail(label + ": the varying '" + name + "' exists");
            const std::string mode_str = op.varying_mode.value_or("vertex_to_frag_light");
            VisualShader::VaryingMode vmode = VisualShader::VARYING_MODE_VERTEX_TO_FRAG_LIGHT;
            if (mode_str == "frag_to_light")
                vmode = VisualShader::VARYING_MODE_FRAG_TO_LIGHT;
            else if (mode_str != "vertex_to_frag_light")
                fail(label + ": unknown varying_mode '" + mode_str + "'");
            const std::string type_str = op.varying_type.value_or("float");
            int type_index = -1;
            for (int t = 0; t < 8; ++t) {
                if (type_str == kVaryingTypes[t]) {
                    type_index = t;
                    break;
                }
            }
            if (type_index < 0)
                fail(label + ": unknown varying_type '" + type_str + "'");
            shader->add_varying(to_godot(name), vmode, static_cast<VisualShader::VaryingType>(type_index));
        } else if (op.op == "remove_varying") {
            const std::string name = op.name.value_or("");
            if (!shader->has_varying(to_godot(name)))
                fail(label + ": there is no varying '" + name + "'");
            shader->remove_varying(to_godot(name));
        } else {
            fail(label + ": unknown operation");
        }
    }
    return aliases;
}

proto::VisualShaderNodeInfo visual_shader_node_info(const Ref<VisualShaderNode> &node, int32_t id,
                                                    const Vector2 &position) {
    proto::VisualShaderNodeInfo info;
    info.id = id;
    info.type = to_std(node->get_class());
    const std::string prefix = "VisualShaderNode";
    if (info.type.rfind(prefix, 0) == 0 && info.type.size() > prefix.size())
        info.caption = info.type.substr(prefix.size());
    else
        info.caption = info.type;
    info.position = {static_cast<double>(position.x), static_cast<double>(position.y)};
    // Stock Godot does not expose VisualShaderNode port introspection methods
    // (get_input_port_count/name/type, get_output_port_count/name/type) to
    // GDExtension; inputs and outputs remain empty.
    static const std::set<std::string> kSkipProps = {"resource_local_to_scene", "resource_path", "resource_name",
                                                     "script", "linked_parent_graph_frame"};
    for (const auto &p : res::property_infos(node.ptr(), true)) {
        const std::string name = to_std(String(p.get("name", "")));
        if (name.empty() || kSkipProps.count(name))
            continue;
        info.properties[name] = res::value_description(node->get(to_godot(name)));
    }
    return info;
}

proto::VisualShaderInfoResult visual_shader_info(const Ref<VisualShader> &shader, const std::string &path,
                                                 const std::optional<std::string> &stage_filter, bool include_code,
                                                 const std::optional<std::map<std::string, std::int64_t>> &aliases,
                                                 const std::optional<std::int64_t> &applied,
                                                 const ShaderCheck *known_check = nullptr) {
    proto::VisualShaderInfoResult r;
    r.path = path;
    r.mode = visual_shader_mode_name(shader->get_mode());

    for (const auto &entry : kVisualShaderStages) {
        if (stage_filter && *stage_filter != entry.name)
            continue;
        const PackedInt32Array ids = shader->get_node_list(entry.type);
        // Every stage holds an output node; list a stage only when it has more, or when asked for.
        if (!stage_filter && ids.size() <= 1)
            continue;
        proto::VisualShaderStage st;
        st.stage = entry.name;
        for (int64_t i = 0; i < ids.size(); ++i) {
            const int32_t id = ids[i];
            Ref<VisualShaderNode> node = shader->get_node(entry.type, id);
            if (node.is_null())
                continue;
            st.nodes.push_back(visual_shader_node_info(node, id, shader->get_node_position(entry.type, id)));
        }
        const TypedArray<Dictionary> conns = shader->get_node_connections(entry.type);
        for (int64_t i = 0; i < conns.size(); ++i) {
            const Dictionary item = conns[i];
            proto::VisualShaderConnection c;
            c.from_node = static_cast<std::int64_t>(item.get("from_node", 0));
            c.from_port = static_cast<std::int64_t>(item.get("from_port", 0));
            c.to_node = static_cast<std::int64_t>(item.get("to_node", 0));
            c.to_port = static_cast<std::int64_t>(item.get("to_port", 0));
            st.connections.push_back(c);
        }
        r.stages.push_back(std::move(st));
    }

    const TypedArray<Dictionary> props = shader->get_property_list();
    for (int64_t i = 0; i < props.size(); ++i) {
        const Dictionary d = props[i];
        const std::string prop_name = to_std(String(d.get("name", "")));
        if (prop_name.rfind("varyings/", 0) != 0)
            continue;
        const std::string vname = prop_name.substr(9);
        const std::string encoded = to_std(String(shader->get(to_godot(prop_name))));
        std::vector<int> parts;
        std::stringstream ss(encoded);
        std::string item;
        while (std::getline(ss, item, ',')) {
            char *end = nullptr;
            const long v = std::strtol(item.c_str(), &end, 10);
            if (end != item.c_str())
                parts.push_back(static_cast<int>(v));
        }
        proto::VisualShaderVarying v;
        v.name = vname;
        v.mode = (!parts.empty() && parts[0] >= 0 && parts[0] < 2) ? kVaryingModes[parts[0]] : "unknown";
        v.type = (parts.size() >= 2 && parts[1] >= 0 && parts[1] < 8) ? kVaryingTypes[parts[1]] : "unknown";
        r.varyings.push_back(std::move(v));
    }

    const std::string code = to_std(shader->get_code());
    ShaderCheck computed;
    const ShaderCheck &check = known_check != nullptr ? *known_check : (computed = check_shader(code, "shader", path));
    r.valid = check.valid;
    r.diagnostics = check.diagnostics;
    if (include_code)
        r.code = code;
    r.aliases = aliases;
    r.applied = applied;
    return r;
}

// ---------------------------------------------------------------------------
// VisualShader handlers

proto::VisualShaderInfoResult visual_shader_create(const proto::VisualShaderCreateRequest &req) {
    const std::string path = validated_shader_path(req.path);
    const Shader::Mode mode = parse_visual_shader_mode(req.mode);
    if (FileAccess::file_exists(to_godot(path)) && !req.overwrite)
        fail("Resource already exists: " + path + "; use --overwrite to replace it");
    Ref<VisualShader> shader;
    shader.instantiate();
    shader->set_mode(mode);
    if (ResourceLoader::get_singleton()->has_cached(to_godot(path)))
        shader->take_over_path(to_godot(path));
    res::save_resource(shader, path);
    return visual_shader_info(shader, path, std::nullopt, false, std::nullopt, std::nullopt);
}

proto::VisualShaderInfoResult visual_shader_get(const proto::VisualShaderGetRequest &req) {
    const std::string path = validated_shader_path(req.path);
    if (req.stage)
        parse_visual_shader_stage(req.stage);
    Ref<VisualShader> shader = load_visual_shader(path);
    return visual_shader_info(shader, path, req.stage, req.include_code, std::nullopt, std::nullopt);
}

proto::VisualShaderNodeTypesResult visual_shader_node_types(const proto::VisualShaderNodeTypesRequest &req) {
    const std::string filter = lower(req.filter.value_or(""));
    auto *classdb = ClassDBSingleton::get_singleton();
    const bool has_is_virtual = classdb->has_method("is_virtual");
    const PackedStringArray inheriters = classdb->get_inheriters_from_class(StringName("VisualShaderNode"));
    proto::VisualShaderNodeTypesResult r;
    for (int64_t i = 0; i < inheriters.size(); ++i) {
        const String gname = inheriters[i];
        const StringName cls(gname);
        if (!classdb->can_instantiate(cls))
            continue;
        if (has_is_virtual && static_cast<bool>(classdb->call("is_virtual", cls)))
            continue;
        const std::string name = to_std(gname);
        if (!filter.empty() && lower(name).find(filter) == std::string::npos)
            continue;
        r.types.push_back(name);
    }
    std::sort(r.types.begin(), r.types.end());
    return r;
}

proto::VisualShaderInfoResult visual_shader_edit(const proto::VisualShaderEditRequest &req) {
    const std::string path = validated_shader_path(req.path);
    Ref<VisualShader> shader = load_visual_shader(path);
    Ref<Resource> dup = shader->duplicate(true);
    auto *raw_copy = Object::cast_to<VisualShader>(dup.ptr());
    if (raw_copy == nullptr)
        fail("Could not copy the VisualShader at " + path);
    Ref<VisualShader> copy(raw_copy);

    // Pass 1: apply operations on the copy and validate generated shader code.
    const auto aliases = apply_visual_shader_operations(req.operations, copy);
    const std::string copy_code = to_std(copy->get_code());
    const ShaderCheck check = check_shader(copy_code, "shader", path);
    if (!check.valid) {
        std::string msg = "The edited graph generates shader code with errors; " + path + " was not changed.";
        for (const auto &d : check.diagnostics) {
            if (d.severity == "error")
                msg += "\n  line " + std::to_string(d.line) + ": " + d.message;
        }
        fail(msg);
    }
    const auto applied = static_cast<std::int64_t>(req.operations.size());
    if (req.dry_run)
        return visual_shader_info(copy, path, std::nullopt, false, aliases, applied, &check);

    // Pass 2: apply on the live resource and save.
    const auto live_aliases = apply_visual_shader_operations(req.operations, shader);
    res::save_resource(shader, path);
    const bool same_code = to_std(shader->get_code()) == copy_code;
    return visual_shader_info(shader, path, std::nullopt, false, live_aliases, applied, same_code ? &check : nullptr);
}

} // namespace

void register_shader_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::shaderCreate>(shader_create);
    d.on<proto::method::shaderGet>(shader_get);
    d.on<proto::method::shaderPatch>(shader_patch);
    d.on<proto::method::shaderValidate>(shader_validate);
    d.on<proto::method::visualShaderCreate>(visual_shader_create);
    d.on<proto::method::visualShaderGet>(visual_shader_get);
    d.on<proto::method::visualShaderNodeTypes>(visual_shader_node_types);
    d.on<proto::method::visualShaderEdit>(visual_shader_edit);
}

} // namespace xo
