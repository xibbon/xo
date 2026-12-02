// file, script and path requests (port of Xogot/Mac/XogotRemoteControl+Files.swift and the
// file*, script* and pathResolve cases in XogotRemoteControl.swift).
//
// Files open in the script editor: stock Godot does not tell which file a
// script editor tab shows, so we pair the ScriptTextEditor tabs with
// ScriptEditor.get_open_scripts() (both are in tab order). Text files that
// are open in the plain text editor are not found.
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/gd_script.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/script_editor.hpp>
#include <godot_cpp/classes/script_editor_base.hpp>
#include <godot_cpp/classes/text_edit.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include "../editor_util.hpp"
#include "../log_capture.hpp"
#include "../xo_editor_plugin.hpp"
#include "base64.hpp"
#include "handlers.hpp"
#include "protocol.hpp"

using namespace godot;
namespace fs = std::filesystem;

namespace xo {

namespace {

// ---------------------------------------------------------------------------
// Paths

/// A res:// or user:// path. A path without a scheme is relative to res://.
/// Swift accepts any path here; xo keeps requests inside the project and the
/// user data folder, because the server can be reached over TCP.
std::string godot_path(const std::string &raw) {
    const std::string res = res_path(raw);
    if (res.rfind("res://", 0) == 0) {
        ensure_inside_project(res);
    } else {
        const String simplified = to_godot(res).simplify_path();
        if (!simplified.begins_with("user://") || simplified.contains("/../") || simplified.ends_with("/.."))
            fail("Path must be inside the user data folder (user://): " + res);
    }
    return res;
}

/// An absolute local path, normalized. The CLI makes relative paths absolute.
fs::path local_path(const std::string &raw) {
    const std::string t = trim(raw);
    if (t.empty())
        fail("Local path may not be empty");
    fs::path p = fs::u8path(t);
    if (!p.is_absolute())
        fail("Local path must be absolute: " + t);
    return p.lexically_normal();
}

std::string utf8(const fs::path &p) { return p.u8string(); }

void ensure_parent_directory(const fs::path &p) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    if (ec)
        fail("Could not create directory " + utf8(p.parent_path()) + ": " + ec.message());
}

bool is_file(const fs::path &p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

std::int64_t size_of(const fs::path &p) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    return ec ? 0 : static_cast<std::int64_t>(size);
}

/// Copies a file and replaces the target. Returns the size of the copy.
std::int64_t overwrite_file(const fs::path &from, const fs::path &to) {
    std::error_code ec;
    if (fs::is_directory(to, ec))
        fail("Destination path is a directory: " + utf8(to));
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec)
        fail("Could not copy file from " + utf8(from) + " to " + utf8(to) + ": " + ec.message());
    return size_of(to);
}

/// Fails when an inline transfer is larger than kMaxInlineFileSize.
void check_inline_size(std::uint64_t size, const std::string &path) {
    if (size > kMaxInlineFileSize)
        fail("File is too large to transfer inline (" + std::to_string(size) + " bytes, the limit is " +
             std::to_string(kMaxInlineFileSize) + "): " + path + ". Copy it with scp, or run xo on the editor machine.");
}

/// Writes bytes and replaces the target. Returns the size written.
std::int64_t overwrite_file_bytes(const std::string &bytes, const fs::path &to) {
    std::error_code ec;
    if (fs::is_directory(to, ec))
        fail("Destination path is a directory: " + utf8(to));
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out)
        fail("Could not write file " + utf8(to));
    return size_of(to);
}

std::string read_file_bytes(const fs::path &from) {
    std::ifstream in(from, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad())
        fail("Could not read file " + utf8(from));
    return bytes;
}

bool has_suffix(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

// ---------------------------------------------------------------------------
// Files open in the script editor

struct OpenFile {
    Ref<Script> script;
    TextEdit *edit = nullptr;

    bool dirty() const { return edit != nullptr && edit->get_version() != edit->get_saved_version(); }
};

std::optional<OpenFile> open_file(const std::string &path) {
    ScriptEditor *se = EditorInterface::get_singleton()->get_script_editor();
    if (se == nullptr)
        return std::nullopt;
    const TypedArray<Script> scripts = se->get_open_scripts();
    const TypedArray<ScriptEditorBase> editors = se->get_open_script_editors();
    std::vector<TextEdit *> edits;
    for (int64_t i = 0; i < editors.size(); ++i) {
        auto *editor = Object::cast_to<ScriptEditorBase>(editors[i]);
        if (editor != nullptr && editor->get_class() == String("ScriptTextEditor"))
            edits.push_back(Object::cast_to<TextEdit>(editor->get_base_editor()));
    }
    const bool paired = static_cast<int64_t>(edits.size()) == scripts.size();
    for (int64_t i = 0; i < scripts.size(); ++i) {
        Ref<Script> script = scripts[i];
        if (script.is_valid() && script->get_path() == to_godot(path))
            return OpenFile{script, paired ? edits[static_cast<std::size_t>(i)] : nullptr};
    }
    return std::nullopt;
}

std::string content_of(const OpenFile &file) {
    if (file.edit != nullptr)
        return to_std(file.edit->get_text());
    return to_std(file.script->get_source_code());
}

/// Tells the editor that a file changed on disk: the file system, a loaded
/// script and an open script editor tab get the new content.
void sync_after_write(const std::string &path, bool existed) {
    if (path.rfind("res://", 0) == 0) {
        if (EditorFileSystem *efs = EditorInterface::get_singleton()->get_resource_filesystem()) {
            if (existed)
                efs->update_file(to_godot(path));
            else
                efs->scan_sources();
        }
    }
    if (!ResourceLoader::get_singleton()->has_cached(to_godot(path)))
        return;
    Ref<Script> script = ResourceLoader::get_singleton()->load(to_godot(path), "Script");
    if (script.is_null())
        return;
    const String content = to_godot(read_text_file(path));
    script->set_source_code(content);
    script->reload(true); // A script with errors keeps its new text; the check reports the errors.
    if (auto open = open_file(path)) {
        if (open->edit != nullptr) {
            if (open->edit->get_text() != content)
                open->edit->set_text(content);
            open->edit->tag_saved_version();
        }
    }
}

/// Writes text to a project file and updates the editor.
void save_text(const std::string &path, const std::string &content) {
    const bool existed = FileAccess::file_exists(to_godot(path));
    write_text_file(path, content);
    sync_after_write(path, existed);
}

std::vector<std::string> split_lines_keep_terminators(const std::string &content) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t i = 0; i < content.size(); ++i) {
        if (content[i] == '\n') {
            out.push_back(content.substr(start, i + 1 - start));
            start = i + 1;
        }
    }
    if (start < content.size())
        out.push_back(content.substr(start));
    return out;
}

std::size_t count_occurrences(const std::string &text, const std::string &needle) {
    std::size_t count = 0;
    for (std::size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + needle.size()))
        ++count;
    return count;
}

// ---------------------------------------------------------------------------
// Script diagnostics

struct ScriptCheck {
    std::string check;
    std::vector<proto::ScriptDiagnostic> diagnostics;
    std::vector<std::string> functions;
};

/// Converts a captured engine error ("Parse Error: text\n   at: res://a.gd:3 @ GDScript::reload()").
proto::ScriptDiagnostic diagnostic_from_log(const std::string &entry, const std::string &path) {
    proto::ScriptDiagnostic d;
    d.severity = "error";
    std::string message = entry;
    const auto at = entry.find("\n   at: ");
    if (at != std::string::npos) {
        message = entry.substr(0, at);
        const std::string where = entry.substr(at + 8);
        const std::string prefix = path + ":";
        if (where.rfind(prefix, 0) == 0)
            d.line = std::atoll(where.c_str() + prefix.size());
    }
    const std::string parse = "Parse Error: ";
    if (message.rfind(parse, 0) == 0)
        message = message.substr(parse.size());
    d.message = message;
    return d;
}

/// Godot 4.4 checks a new GDScript's class_name against the global classes
/// with its own path, and set_path_cache() does not set that path (4.5+
/// does). So the copy of a file that declares its own registered class fails
/// with "hides a global script class". The declaration is removed: the rest
/// of its line (for example "extends Node") moves to column 0, so it is not
/// indented, and the line numbers stay the same.
std::string without_own_class_name(const std::string &path, const std::string &content) {
    const Dictionary v = Engine::get_singleton()->get_version_info();
    if (int64_t(v.get("major", 4)) > 4 || int64_t(v.get("minor", 0)) >= 5)
        return content;
    static const std::regex class_name(R"((^|\n)([ \t]*class_name[ \t]+)([A-Za-z_][A-Za-z0-9_]*)([ \t]*))");
    std::smatch m;
    if (!std::regex_search(content, m, class_name))
        return content;
    const String name = to_godot(m[3].str());
    const TypedArray<Dictionary> list = ProjectSettings::get_singleton()->get_global_class_list();
    for (int64_t i = 0; i < list.size(); ++i) {
        const Dictionary c = list[i];
        if (String(c.get("class", "")) == name && String(c.get("path", "")) == to_godot(path)) {
            std::string out = content;
            out.erase(static_cast<std::size_t>(m.position(2)),
                      static_cast<std::size_t>(m.length(2) + m.length(3) + m.length(4)));
            return out;
        }
    }
    return content;
}

/// Compiles the text in a new GDScript that has the path of the file, so
/// class_name and relative preloads resolve, but the loaded script stays as
/// it is. Stock Godot reports only the first error and no warnings, so a
/// script with errors gets check "partial".
ScriptCheck script_diagnostics(const std::string &path, const std::string &content) {
    ScriptCheck out;
    if (!has_suffix(path, ".gd")) {
        out.check = "partial";
        return out;
    }
    LogCapture &log = LogCapture::get();
    log.drain();
    const std::uint64_t mark = log.next_seq();

    Ref<GDScript> script;
    script.instantiate();
    script->set_source_code(to_godot(without_own_class_name(path, content)));
    script->set_path_cache(to_godot(path));
    const Error rc = script->reload();
    if (rc == OK) {
        out.check = "full";
        const TypedArray<Dictionary> methods = script->get_script_method_list();
        for (int64_t i = 0; i < methods.size(); ++i) {
            const Dictionary m = methods[i];
            const std::string name = to_std(String(m.get("name", "")));
            if (std::find(out.functions.begin(), out.functions.end(), name) == out.functions.end())
                out.functions.push_back(name);
        }
        return out;
    }
    out.check = "partial";
    for (const auto &e : log.since(mark)) {
        if (e.source == "script" || e.source == "error")
            out.diagnostics.push_back(diagnostic_from_log(e.text, path));
    }
    if (out.diagnostics.empty()) {
        proto::ScriptDiagnostic d;
        d.severity = "error";
        d.message = "Could not compile the script (error " + std::to_string(static_cast<int>(rc)) + ")";
        out.diagnostics.push_back(d);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Script outline

std::string outline_type_name(const Dictionary &d) {
    const int64_t type = d.get("type", 0);
    const std::string class_name = to_std(String(d.get("class_name", "")));
    if (type == Variant::NIL)
        return "Variant";
    if (type == Variant::OBJECT)
        return class_name.empty() ? "Object" : class_name;
    return class_name.empty() ? to_std(Variant::get_type_name(static_cast<Variant::Type>(type))) : class_name;
}

std::vector<proto::ScriptOutlineArgument> outline_arguments(const Dictionary &d) {
    std::vector<proto::ScriptOutlineArgument> out;
    const Array args = d.get("args", Array());
    for (int64_t i = 0; i < args.size(); ++i) {
        const Dictionary a = args[i];
        proto::ScriptOutlineArgument arg;
        arg.name = to_std(String(a.get("name", "")));
        arg.type = outline_type_name(a);
        out.push_back(arg);
    }
    return out;
}

/// The type name that the inspector shows (XPropInfo.getUserVisibleName).
std::string visible_type_name(const Dictionary &p) {
    const int64_t type = p.get("type", 0);
    const int64_t usage = p.get("usage", 0);
    const int64_t hint = p.get("hint", 0);
    const String class_name = p.get("class_name", "");
    const String hint_string = p.get("hint_string", "");
    switch (type) {
    case Variant::NIL:
        return "Variant";
    case Variant::INT:
        if ((usage & PROPERTY_USAGE_CLASS_IS_ENUM) && !class_name.is_empty() && !class_name.begins_with("res://"))
            return to_std(class_name);
        return "int";
    case Variant::ARRAY:
        if (hint == PROPERTY_HINT_ARRAY_TYPE && !hint_string.is_empty() && !hint_string.begins_with("res://"))
            return "[" + to_std(hint_string) + "]";
        return "Array";
    case Variant::OBJECT:
        return class_name.is_empty() ? "Object" : to_std(class_name);
    default:
        return to_std(Variant::get_type_name(static_cast<Variant::Type>(type)));
    }
}

std::string clip(const std::string &text, std::size_t limit) {
    if (text.size() <= limit)
        return text;
    std::size_t cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
        --cut; // Do not cut a UTF-8 sequence.
    return text.substr(0, cut) + "\xE2\x80\xA6";
}

proto::ScriptOutlineResult script_outline(const std::string &path) {
    Ref<Script> script = ResourceLoader::get_singleton()->load(to_godot(path), "Script");
    if (script.is_null())
        fail("Could not load script: " + path);
    proto::ScriptOutlineResult r;
    r.path = path;
    const std::string global_name = to_std(String(script->get_global_name()));
    if (!global_name.empty())
        r.class_name = global_name;
    r.base_class = to_std(String(script->get_instance_base_type()));
    Ref<Script> base = script->get_base_script();
    if (base.is_valid() && !base->get_path().is_empty())
        r.base_script = to_std(base->get_path());

    const TypedArray<Dictionary> methods = script->get_script_method_list();
    for (int64_t i = 0; i < methods.size(); ++i) {
        const Dictionary m = methods[i];
        if (!m.has("name"))
            continue;
        proto::ScriptOutlineMethod method;
        method.name = to_std(String(m["name"]));
        method.args = outline_arguments(m);
        method.return_type = m.has("return") ? outline_type_name(m["return"]) : "void";
        method.is_static = (int64_t(m.get("flags", 0)) & METHOD_FLAG_STATIC) != 0;
        r.methods.push_back(method);
    }
    const TypedArray<Dictionary> signals = script->get_script_signal_list();
    for (int64_t i = 0; i < signals.size(); ++i) {
        const Dictionary s = signals[i];
        if (!s.has("name"))
            continue;
        proto::ScriptOutlineSignal sig;
        sig.name = to_std(String(s["name"]));
        sig.args = outline_arguments(s);
        r.signals.push_back(sig);
    }
    const TypedArray<Dictionary> props = script->get_script_property_list();
    for (int64_t i = 0; i < props.size(); ++i) {
        const Dictionary p = props[i];
        const int64_t usage = p.get("usage", 0);
        if (!(usage & PROPERTY_USAGE_SCRIPT_VARIABLE))
            continue;
        proto::ScriptOutlineProperty prop;
        prop.name = to_std(String(p.get("name", "")));
        prop.type = visible_type_name(p);
        prop.exported = (usage & PROPERTY_USAGE_EDITOR) != 0;
        r.properties.push_back(prop);
    }
    const Dictionary constants = script->get_script_constant_map();
    const Array keys = constants.keys();
    for (int64_t i = 0; i < keys.size(); ++i) {
        proto::ScriptOutlineConstant c;
        c.name = to_std(String(keys[i]));
        c.value = clip(variant_text(constants[keys[i]]), 256);
        r.constants.push_back(c);
    }
    std::sort(r.constants.begin(), r.constants.end(), [](const auto &a, const auto &b) { return a.name < b.name; });
    return r;
}

// ---------------------------------------------------------------------------
// File search

/// Case-insensitive glob with * and ? (XogotProjectFiles.globMatches).
bool glob_matches(const std::string &text, const std::string &pattern) {
    const std::string t = lower(text), p = lower(pattern);
    std::size_t ti = 0, pi = 0, star = std::string::npos, mark = 0;
    while (ti < t.size()) {
        if (pi < p.size() && (p[pi] == '?' || p[pi] == t[ti])) {
            ++ti;
            ++pi;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = ti;
        } else if (star != std::string::npos) {
            pi = star + 1;
            ti = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*')
        ++pi;
    return pi == p.size();
}

bool is_ignored_directory(const String &dir) {
    return FileAccess::file_exists(dir.ends_with("/") ? dir + String(".gdignore") : dir + String("/.gdignore"));
}

/// Depth-first walk of res://, sorted by name. `visit` returns false to stop.
template <class F> bool walk_project(const String &dir, const F &visit) {
    if (is_ignored_directory(dir))
        return true;
    Ref<DirAccess> da = DirAccess::open(dir);
    if (da.is_null() || da->list_dir_begin() != OK)
        return true;
    std::vector<std::pair<String, bool>> entries;
    for (String name = da->get_next(); !name.is_empty(); name = da->get_next()) {
        if (name != "." && name != "..")
            entries.emplace_back(name, da->current_is_dir());
    }
    da->list_dir_end();
    std::sort(entries.begin(), entries.end(),
              [](const auto &a, const auto &b) { return a.first.nocasecmp_to(b.first) < 0; });
    for (const auto &[name, is_dir] : entries) {
        if (is_dir && (name == ".godot" || name == ".import"))
            continue;
        const String full = dir.ends_with("/") ? dir + name : dir + String("/") + name;
        if (is_dir) {
            if (!walk_project(full, visit))
                return false;
        } else if (!visit(full)) {
            return false;
        }
    }
    return true;
}

proto::FileSearchResult file_search(const proto::FileSearchRequest &req) {
    const std::string name = trim(req.name.value_or(""));
    const std::string type = trim(req.type.value_or(""));
    const std::string path_filter = lower(trim(req.path.value_or("")));
    std::set<std::string> extensions;
    for (const auto &e : req.extensions) {
        std::string x = lower(e);
        const auto b = x.find_first_not_of(". ");
        const auto end = x.find_last_not_of(". ");
        if (b != std::string::npos)
            extensions.insert(x.substr(b, end - b + 1));
    }
    const std::int64_t limit = req.limit > 0 ? req.limit : 500;
    EditorFileSystem *efs = EditorInterface::get_singleton()->get_resource_filesystem();
    auto *classdb = ClassDBSingleton::get_singleton();

    proto::FileSearchResult result;
    walk_project(String("res://"), [&](const String &gpath) {
        const std::string path = to_std(gpath);
        const std::string file_name = to_std(gpath.get_file());
        if (!name.empty() && !glob_matches(file_name, name))
            return true;
        if (!path_filter.empty() && lower(path).find(path_filter) == std::string::npos)
            return true;
        if (!extensions.empty() && !extensions.count(lower(to_std(gpath.get_extension()))))
            return true;
        const std::string resource_type = efs != nullptr ? to_std(efs->get_file_type(gpath)) : "";
        if (!type.empty()) {
            if (resource_type.empty())
                return true;
            if (resource_type != type && !classdb->is_parent_class(to_godot(resource_type), to_godot(type)))
                return true;
        }
        if (static_cast<std::int64_t>(result.files.size()) >= limit) {
            result.truncated = true;
            return false;
        }
        proto::FileSearchEntry entry;
        entry.path = path;
        if (!resource_type.empty())
            entry.type = resource_type;
        entry.size = size_of(fs::u8path(global_path(path)));
        result.files.push_back(entry);
        return true;
    });
    return result;
}

std::set<std::string> global_script_classes() {
    std::set<std::string> out;
    const TypedArray<Dictionary> list = ProjectSettings::get_singleton()->get_global_class_list();
    for (int64_t i = 0; i < list.size(); ++i) {
        const Dictionary d = list[i];
        out.insert(to_std(String(d.get("class", ""))));
    }
    return out;
}

EditorFileSystem *require_filesystem() {
    EditorFileSystem *efs = EditorInterface::get_singleton()->get_resource_filesystem();
    if (efs == nullptr)
        fail("The editor filesystem is not available");
    return efs;
}

std::uint64_t now_msec() { return Time::get_singleton()->get_ticks_msec(); }

proto::FileScanResult scan_result(const std::set<std::string> &before, std::uint64_t start,
                                  const std::vector<std::string> &watch_paths = {}) {
    proto::FileScanResult r;
    EditorFileSystem *efs = require_filesystem();
    r.scanning = efs->is_scanning();
    r.duration_ms = static_cast<std::int64_t>(now_msec() - start);
    const auto after = global_script_classes();
    std::set_difference(after.begin(), after.end(), before.begin(), before.end(),
                        std::back_inserter(r.script_classes_added));
    std::set_difference(before.begin(), before.end(), after.begin(), after.end(),
                        std::back_inserter(r.script_classes_removed));
    const bool importing = filesystem_busy() && !r.scanning;
    if (importing)
        r.importing = true;
    if (!watch_paths.empty()) {
        std::vector<std::string> pending;
        for (const auto &raw : watch_paths) {
            const std::string p = godot_path(raw);
            if (efs->get_file_type(to_godot(p)).is_empty() ||
                !ResourceLoader::get_singleton()->exists(to_godot(p)))
                pending.push_back(p);
        }
        if (!pending.empty())
            r.pending = std::move(pending);
    }
    return r;
}

// ---------------------------------------------------------------------------
// Handlers

/// With `content` the bytes come in the request (a client on another
/// machine); `local_path` is then only reported back. Without it, the editor
/// copies `local_path` on its own machine.
proto::FileTransferResult file_send(const proto::FileSendRequest &req) {
    std::optional<std::string> bytes;
    if (req.content)
        bytes = base64_decode(*req.content);
    const std::string reported_local = bytes ? trim(req.local_path) : std::string();
    const fs::path local = bytes ? fs::path() : local_path(req.local_path);
    const std::string path = godot_path(req.godot_path);
    const fs::path target = fs::u8path(global_path(path));
    if (bytes)
        check_inline_size(bytes->size(), path);
    else if (!is_file(local))
        fail("Local source file not found: " + utf8(local));
    const PackedStringArray scenes = EditorInterface::get_singleton()->get_open_scenes();
    if (scenes.has(to_godot(path)))
        fail("Cannot overwrite an open scene file: " + path);
    if (auto open = open_file(path); open && open->dirty())
        fail("Cannot overwrite an open edited file with unsaved changes: " + path + ". Run `xo file save " + path +
             "` first, or discard the editor changes before retrying.");
    std::error_code ec;
    const bool existed = fs::exists(target, ec);
    ensure_parent_directory(target);
    proto::FileTransferResult r;
    r.byte_count = bytes ? overwrite_file_bytes(*bytes, target) : overwrite_file(local, target);
    sync_after_write(path, existed);
    r.godot_path = path;
    r.local_path = bytes ? reported_local : utf8(local);
    return r;
}

/// With `inline` the bytes go back in `content` and the editor does not
/// write `local_path` (it is on the client machine).
proto::FileTransferResult file_get(const proto::FileGetRequest &req) {
    const std::string path = godot_path(req.godot_path);
    const fs::path local = req.inline_ ? fs::path() : local_path(req.local_path);
    const fs::path source = fs::u8path(global_path(path));
    if (auto open = open_file(path); open && open->dirty())
        fail("Cannot export file with unsaved editor changes: " + path + ". Run `xo file save " + path +
             "` first, then retry `xo file get`.");
    if (!is_file(source))
        fail("Godot file not found: " + path);
    proto::FileTransferResult r;
    if (req.inline_) {
        check_inline_size(static_cast<std::uint64_t>(size_of(source)), path);
        const std::string bytes = read_file_bytes(source);
        r.byte_count = static_cast<std::int64_t>(bytes.size());
        r.content = base64_encode(bytes);
        r.godot_path = path;
        r.local_path = trim(req.local_path);
        return r;
    }
    ensure_parent_directory(local);
    r.byte_count = overwrite_file(source, local);
    r.godot_path = path;
    r.local_path = utf8(local);
    return r;
}

proto::FileSaveResult file_save(const proto::FileSaveRequest &req) {
    const std::string path = godot_path(req.path);
    auto open = open_file(path);
    if (!open)
        fail("File is not open in the editor: " + path);
    write_text_file(path, content_of(*open));
    sync_after_write(path, true);
    proto::FileSaveResult r;
    r.path = path;
    r.resolved_path = global_path(path);
    return r;
}

proto::FileReadResult file_read(const proto::FileReadRequest &req) {
    const std::string path = godot_path(req.path);
    if (req.offset < 0)
        fail("Offset must be 0 or greater");
    if (req.limit && *req.limit < 0)
        fail("Limit must be 0 or greater");
    const auto lines = split_lines_keep_terminators(read_text_file(path));
    const auto total = static_cast<std::int64_t>(lines.size());
    const std::int64_t start = std::min(req.offset, total);
    const std::int64_t end = req.limit ? std::min(start + *req.limit, total) : total;
    proto::FileReadResult r;
    r.path = path;
    r.resolved_path = global_path(path);
    r.offset = req.offset;
    r.limit = req.limit;
    r.total_lines = total;
    r.returned_lines = end - start;
    for (std::int64_t i = start; i < end; ++i)
        r.content += lines[static_cast<std::size_t>(i)];
    return r;
}

proto::FileEditResult file_edit(const proto::FileEditRequest &req) {
    const std::string path = godot_path(req.path);
    if (req.edits.empty())
        fail("Provide at least one edit");
    auto open = open_file(path);
    const std::string original = open ? content_of(*open) : read_text_file(path);

    struct Applied {
        std::size_t pos, length;
        std::string replacement;
    };
    std::vector<Applied> applied;
    for (std::size_t i = 0; i < req.edits.size(); ++i) {
        const auto &edit = req.edits[i];
        const std::string n = std::to_string(i + 1);
        if (edit.old_text.empty())
            fail("Edit " + n + " has an empty oldText");
        std::size_t count = 0;
        std::size_t first = std::string::npos;
        for (std::size_t pos = original.find(edit.old_text); pos != std::string::npos;
             pos = original.find(edit.old_text, pos + 1)) {
            if (count++ == 0)
                first = pos;
        }
        if (count == 0)
            fail("Could not find oldText for edit " + n + " in " + path);
        if (count > 1)
            fail("oldText for edit " + n + " appears " + std::to_string(count) + " times in " + path +
                 "; it must be unique in the original file");
        applied.push_back({first, edit.old_text.size(), edit.new_text});
    }
    std::sort(applied.begin(), applied.end(), [](const Applied &a, const Applied &b) { return a.pos < b.pos; });
    for (std::size_t i = 1; i < applied.size(); ++i) {
        if (applied[i - 1].pos + applied[i - 1].length > applied[i].pos)
            fail("Edits must not overlap or nest in the original file");
    }
    std::string updated = original;
    for (auto it = applied.rbegin(); it != applied.rend(); ++it)
        updated.replace(it->pos, it->length, it->replacement);
    save_text(path, updated);

    proto::FileEditResult r;
    r.path = path;
    r.resolved_path = global_path(path);
    r.edits_applied = static_cast<std::int64_t>(applied.size());
    return r;
}

proto::FileReimportResult file_reimport(const proto::FileReimportRequest &req) {
    EditorFileSystem *efs = require_filesystem();
    proto::FileReimportResult r;
    PackedStringArray importable;
    for (const auto &raw : req.paths) {
        const std::string path = godot_path(raw);
        proto::FileReimportEntry entry;
        entry.path = path;
        if (!FileAccess::file_exists(to_godot(path))) {
            entry.status = "missing";
            r.entries.push_back(entry);
            continue;
        }
        const std::string type = to_std(efs->get_file_type(to_godot(path)));
        if (!type.empty())
            entry.type = type;
        if (!FileAccess::file_exists(to_godot(path + ".import"))) {
            entry.status = "not_importable";
            r.entries.push_back(entry);
            continue;
        }
        importable.push_back(to_godot(path));
        // reimport_files does not report a result; "requested" is all we know.
        entry.status = "requested";
        r.entries.push_back(entry);
    }
    if (!importable.is_empty())
        efs->reimport_files(importable);
    r.requested = importable.size();
    return r;
}

proto::ScriptCreateResult script_create(const proto::ScriptCreateRequest &req) {
    const std::string path = godot_path(req.path);
    // Batch validation refuses this case too. An overwrite cannot be undone.
    if (FileAccess::file_exists(to_godot(path)))
        fail("a file already exists at " + path);
    save_text(path, req.content);
    const ScriptCheck check = script_diagnostics(path, req.content);
    proto::ScriptCreateResult r;
    r.path = path;
    r.resolved_path = global_path(path);
    r.byte_count = static_cast<std::int64_t>(req.content.size());
    r.check = check.check;
    r.diagnostics = check.diagnostics;
    return r;
}

proto::ScriptPatchResult script_patch(const proto::ScriptPatchRequest &req) {
    const std::string path = godot_path(req.path);
    if (req.old_text.empty())
        fail("oldText may not be empty");
    const std::string original = read_text_file(path);
    const std::size_t matches = count_occurrences(original, req.old_text);
    if (matches == 0)
        fail("Could not find the requested text in " + path);
    if (!req.replace_all && matches > 1)
        fail("The requested text appears " + std::to_string(matches) + " times in " + path +
             "; use --replace-all to replace every occurrence");
    std::string updated;
    std::size_t start = 0;
    std::size_t done = 0;
    for (std::size_t pos = original.find(req.old_text); pos != std::string::npos && (req.replace_all || done == 0);
         pos = original.find(req.old_text, start)) {
        updated += original.substr(start, pos - start) + req.new_text;
        start = pos + req.old_text.size();
        ++done;
    }
    updated += original.substr(start);
    save_text(path, updated);

    const ScriptCheck check = script_diagnostics(path, updated);
    proto::ScriptPatchResult r;
    r.path = path;
    r.resolved_path = global_path(path);
    r.replacements = static_cast<std::int64_t>(done);
    r.check = check.check;
    r.diagnostics = check.diagnostics;
    return r;
}

proto::ScriptCheckResult script_check(const proto::ScriptCheckRequest &req) {
    const std::string path = godot_path(req.path);
    const ScriptCheck check = script_diagnostics(path, read_text_file(path));
    proto::ScriptCheckResult r;
    r.path = path;
    r.check = check.check;
    r.diagnostics = check.diagnostics;
    r.functions = check.functions;
    return r;
}

Node *resolve_script_target(const std::string &requested, Node *root) {
    Node *node = resolve_node(requested, root);
    if (node == nullptr)
        fail("Could not resolve node path: " + requested);
    return node;
}

proto::ScriptAttachResult script_attach(const proto::ScriptAttachRequest &req) {
    Node *root = edited_scene_root();
    const std::string node_path = trim(req.node_path);
    const std::string script_path = godot_path(req.script_path);
    Node *node = resolve_script_target(node_path, root);
    Ref<Script> script = ResourceLoader::get_singleton()->load(to_godot(script_path), "Script");
    if (script.is_null())
        fail("Could not load script: " + script_path);
    const Variant old_script = node->get_script();
    UndoAction action("Assign Script");
    action->add_do_method(node, "set_script", script);
    action->add_undo_method(node, "set_script", old_script);
    action.commit();
    EditorInterface::get_singleton()->mark_scene_as_unsaved();
    proto::ScriptAttachResult r;
    r.node_path = node_path;
    r.script_path = script_path;
    return r;
}

proto::ScriptDetachResult script_detach(const proto::ScriptDetachRequest &req) {
    Node *root = edited_scene_root();
    const std::string node_path = trim(req.node_path);
    Node *node = resolve_script_target(node_path, root);
    const Variant old_script = node->get_script();
    if (old_script.get_type() == Variant::NIL || static_cast<Object *>(old_script) == nullptr)
        fail("Node has no script attached: " + node_path);
    UndoAction action("Detach Script");
    action->add_do_method(node, "set_script", Variant());
    action->add_undo_method(node, "set_script", old_script);
    action.commit();
    EditorInterface::get_singleton()->mark_scene_as_unsaved();
    proto::ScriptDetachResult r;
    r.node_path = node_path;
    return r;
}

/// The number of sources_changed signals. The editor sends one at the end of
/// each scan, after it imports the files that the scan found.
std::uint64_t g_scans_done = 0;

void on_sources_changed(bool) {
    ++g_scans_done;
}

} // namespace

void register_file_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    XoEditorPlugin *p = &plugin;

    d.on<proto::method::pathResolve>([](const proto::PathResolveRequest &req) {
        proto::PathResolveResult r;
        r.path = godot_path(req.path);
        r.resolved_path = global_path(r.path);
        return r;
    });
    d.on<proto::method::fileSend>(file_send);
    d.on<proto::method::fileGet>(file_get);
    d.on<proto::method::fileSave>(file_save);
    d.on<proto::method::fileRead>(file_read);
    d.on<proto::method::fileEdit>(file_edit);
    d.on<proto::method::fileSearch>(file_search);
    d.on<proto::method::fileReimport>(file_reimport);

    d.on_async<proto::method::fileScan>([p](const proto::FileScanRequest &req, const Reply &reply) {
        EditorFileSystem *efs = require_filesystem();
        const auto before = global_script_classes();
        const std::uint64_t start = now_msec();
        const Callable counter = callable_mp_static(&on_sources_changed);
        if (!efs->is_connected("sources_changed", counter))
            efs->connect("sources_changed", counter);
        const bool was_scanning = efs->is_scanning();
        const std::uint64_t scans_before = g_scans_done;
        efs->scan();
        const std::vector<std::string> watch_paths = req.paths.value_or(std::vector<std::string>{});
        if (!req.wait) {
            reply.ok(json(scan_result(before, start, watch_paths)));
            return;
        }
        // is_scanning() goes false when the scan thread stops, but the editor
        // imports the files some frames later, so wait for sources_changed.
        // scan() does nothing while a scan runs or waits to be processed; that
        // scan can have started before the caller changed the files, so scan
        // again when it ends. (Without threads, scan() is done on return.)
        const bool started = !was_scanning && efs->is_scanning();
        auto rescan = std::make_shared<bool>(!started && g_scans_done == scans_before);
        auto target = std::make_shared<std::uint64_t>(scans_before + 1);
        const std::uint64_t deadline = start + static_cast<std::uint64_t>(std::clamp<std::int64_t>(
                                                   req.timeout_ms.value_or(60000), 0, 3600000));
        p->dispatcher().add_poller([=]() {
            if ((g_scans_done < *target || filesystem_busy()) && now_msec() < deadline)
                return false;
            if (*rescan && now_msec() < deadline) {
                *rescan = false;
                *target = g_scans_done + 1;
                EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
                fs->scan();
                if (g_scans_done >= *target || fs->is_scanning())
                    return false;
            }
            if (!watch_paths.empty() && now_msec() < deadline) {
                EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
                for (const auto &raw : watch_paths) {
                    const std::string gp = godot_path(raw);
                    if (fs->get_file_type(to_godot(gp)).is_empty() ||
                        !ResourceLoader::get_singleton()->exists(to_godot(gp)))
                        return false;
                }
            }
            reply.ok(json(scan_result(before, start, watch_paths)));
            return true;
        });
    });

    d.on<proto::method::scriptCreate>(script_create);
    d.on<proto::method::scriptPatch>(script_patch);
    d.on<proto::method::scriptCheck>(script_check);
    d.on<proto::method::scriptOutline>(
        [](const proto::ScriptOutlineRequest &req) { return script_outline(godot_path(req.path)); });
    d.on<proto::method::scriptAttach>(script_attach);
    d.on<proto::method::scriptDetach>(script_detach);
}

} // namespace xo
