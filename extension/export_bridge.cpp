#include "export_bridge.hpp"

#include <algorithm>
#include <map>

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_plugin.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/timer.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "editor_util.hpp"
#include "godot_util.hpp"

using namespace godot;

namespace xo {

namespace {

const char *kPresetsFile = "res://export_presets.cfg";

struct BridgeState {
    EditorPlugin *plugin = nullptr;
    Ref<XoExportProbe> probe;
    std::map<std::uint64_t, Ref<EditorExportPlatform>> platforms; // by instance id
    ObjectID editor_export;
    std::uint64_t reload_frame = 0;
};

BridgeState &state() {
    static BridgeState s;
    return s;
}

std::uint64_t frames() { return Engine::get_singleton()->get_process_frames(); }

/// get_name() of the built-in platforms: it is not bound, so the class tells.
std::string platform_name(const Ref<EditorExportPlatform> &platform) {
    static const std::map<std::string, std::string> kBuiltIn = {
        {"EditorExportPlatformWindows", "Windows Desktop"},
        {"EditorExportPlatformLinuxBSD", "Linux"},
        {"EditorExportPlatformMacOS", "macOS"},
        {"EditorExportPlatformWeb", "Web"},
        {"EditorExportPlatformAndroid", "Android"},
        {"EditorExportPlatformIOS", "iOS"},
        {"EditorExportPlatformVisionOS", "visionOS"},
    };
    const auto found = kBuiltIn.find(to_std(platform->get_class()));
    if (found != kBuiltIn.end())
        return found->second;
    // A platform from a script or an extension implements _get_name.
    if (platform->has_method("_get_name")) {
        const String name = platform->call("_get_name");
        if (!name.is_empty())
            return to_std(name);
    }
    return to_std(platform->get_os_name());
}

/// The EditorExport node, which owns the presets and their save timer.
Node *editor_export_node() {
    BridgeState &s = state();
    if (Object *cached = ObjectDB::get_instance(s.editor_export))
        return Object::cast_to<Node>(cached);
    SceneTree *tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
    if (tree == nullptr)
        return nullptr;
    TypedArray<Node> found = tree->get_root()->find_children("*", "EditorExport", true, false);
    if (found.is_empty())
        return nullptr;
    Node *node = Object::cast_to<Node>(found[0]);
    s.editor_export = node->get_instance_id();
    return node;
}

Timer *save_timer() {
    Node *node = editor_export_node();
    if (node == nullptr)
        return nullptr;
    for (int64_t i = 0; i < node->get_child_count(true); ++i) {
        if (Timer *timer = Object::cast_to<Timer>(node->get_child(i, true)))
            return timer;
    }
    return nullptr;
}

/// (platform, name) of each [preset.N] section, in order.
std::vector<std::pair<std::string, std::string>> file_order() {
    std::vector<std::pair<std::string, std::string>> out;
    Ref<ConfigFile> cfg;
    cfg.instantiate();
    if (cfg->load(kPresetsFile) != OK)
        return out;
    for (int64_t i = 0;; ++i) {
        const String section = "preset." + String::num_int64(i);
        if (!cfg->has_section(section))
            break;
        out.emplace_back(to_std(String(cfg->get_value(section, "platform", ""))),
                         to_std(String(cfg->get_value(section, "name", ""))));
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Probe and reload platform

String XoExportProbe::_get_name() const { return "xo"; }

bool XoExportProbe::_should_update_export_options(const Ref<EditorExportPlatform> &platform) const {
    export_bridge::note_platform(platform);
    return false;
}

String XoReloadPlatform::_get_name() const { return "xo-reload"; }
String XoReloadPlatform::_get_os_name() const { return "xo-reload"; }
Ref<Texture2D> XoReloadPlatform::_get_logo() const { return {}; }
PackedStringArray XoReloadPlatform::_get_platform_features() const { return {}; }
PackedStringArray XoReloadPlatform::_get_preset_features(const Ref<EditorExportPreset> &) const { return {}; }
PackedStringArray XoReloadPlatform::_get_binary_extensions(const Ref<EditorExportPreset> &) const { return {}; }

// ---------------------------------------------------------------------------

namespace export_bridge {

void attach(EditorPlugin *plugin) {
    BridgeState &s = state();
    if (s.plugin != nullptr)
        return;
    s.plugin = plugin;
    s.probe.instantiate();
    plugin->add_export_plugin(s.probe);
}

void detach(EditorPlugin *plugin) {
    BridgeState &s = state();
    if (s.plugin != plugin)
        return;
    plugin->remove_export_plugin(s.probe);
    s.probe.unref();
    s.platforms.clear();
    s.plugin = nullptr;
}

void note_platform(const Ref<EditorExportPlatform> &platform) {
    if (platform.is_null() || Object::cast_to<XoReloadPlatform>(platform.ptr()) != nullptr)
        return;
    state().platforms.emplace(platform->get_instance_id(), platform);
}

std::vector<ExportPlatformRef> platforms() {
    std::vector<ExportPlatformRef> out;
    for (const auto &[id, platform] : state().platforms)
        out.push_back({platform_name(platform), to_std(platform->get_os_name()), platform});
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.name < b.name; });
    return out;
}

const ExportPlatformRef *find_platform(const std::string &name) {
    static std::vector<ExportPlatformRef> cache;
    cache = platforms();
    for (const auto &p : cache) {
        if (p.name == name)
            return &p;
    }
    return nullptr;
}

std::vector<ExportPresetRef> presets() {
    flush();
    const auto order = file_order();
    std::vector<ExportPresetRef> out;
    for (const auto &p : platforms()) {
        const Array list = p.platform->get_current_presets();
        for (int64_t i = 0; i < list.size(); ++i) {
            Ref<EditorExportPreset> preset = list[i];
            if (preset.is_null())
                continue;
            ExportPresetRef ref{p.name, to_std(preset->get_preset_name()), -1, p.platform, preset};
            out.push_back(ref);
        }
    }
    // The index is the position in the file. Two presets with the same
    // identity take the positions in turn.
    std::vector<bool> used(order.size(), false);
    std::int64_t next = static_cast<std::int64_t>(order.size());
    for (auto &ref : out) {
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (!used[i] && order[i].first == ref.platform_name && order[i].second == ref.name) {
                used[i] = true;
                ref.index = static_cast<std::int64_t>(i);
                break;
            }
        }
        if (ref.index < 0)
            ref.index = next++;
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.index < b.index; });
    return out;
}

std::optional<ExportPresetRef> find_preset(const std::string &platform, const std::string &preset) {
    for (auto &ref : presets()) {
        if (ref.platform_name == platform && ref.name == preset)
            return ref;
    }
    return std::nullopt;
}

ExportPresetRef require_preset(const std::string &platform, const std::string &preset) {
    if (auto ref = find_preset(platform, preset))
        return *ref;
    fail("Export preset not found: " + platform + " / " + preset);
}

bool flush() {
    Timer *timer = save_timer();
    if (timer == nullptr || timer->is_stopped())
        return false;
    timer->stop();
    timer->emit_signal("timeout");
    return true;
}

void save() {
    Timer *timer = save_timer();
    if (timer == nullptr)
        fail("The editor export system is not available");
    timer->stop();
    timer->emit_signal("timeout");
}

void edit_config(const std::function<void(Ref<ConfigFile> &)> &edit) {
    BridgeState &s = state();
    if (s.plugin == nullptr)
        fail("The editor export system is not available");
    flush();
    Ref<ConfigFile> cfg;
    cfg.instantiate();
    const Error loaded = cfg->load(kPresetsFile);
    if (loaded != OK && loaded != ERR_FILE_NOT_FOUND)
        fail("Cannot read export_presets.cfg (error " + std::to_string(int(loaded)) + ")");
    edit(cfg);
    const Error saved = cfg->save(kPresetsFile);
    if (saved != OK)
        fail("Cannot write export_presets.cfg (error " + std::to_string(int(saved)) + ")");
    // Adding or removing a platform makes EditorExport load the file again
    // on its next frame.
    Ref<XoReloadPlatform> reload;
    reload.instantiate();
    s.plugin->add_export_platform(reload);
    s.plugin->remove_export_platform(reload);
    s.reload_frame = frames() + 2;
}

bool reloaded() { return frames() >= state().reload_frame; }

bool runnable_section_format() {
    const Dictionary v = Engine::get_singleton()->get_version_info();
    const int64_t major = v.get("major", 4), minor = v.get("minor", 0);
    return major > 4 || (major == 4 && minor >= 7);
}

} // namespace export_bridge

} // namespace xo
