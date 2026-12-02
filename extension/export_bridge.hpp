// Access to the editor's export system through the public API.
//
// Stock Godot does not expose the list of export platforms or presets, and a
// preset has no setters. The bridge works around this:
// - XoExportProbe is an EditorExportPlugin. Every frame the editor asks each
//   export plugin whether a platform's options changed, and gives it the
//   platform object. The probe keeps these objects. The presets of a platform
//   come from EditorExportPlatform::get_current_presets().
// - Preset options are properties of the preset object: get_property_list(),
//   get() and set(). A set() starts the editor's save timer.
// - Other preset data (name, runnable, filters, and the preset list itself)
//   is changed in export_presets.cfg. Then the bridge adds and removes
//   XoReloadPlatform, which makes the editor load the file again.
//
// Everything here runs on the main thread.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <godot_cpp/classes/config_file.hpp>
#include <godot_cpp/classes/editor_export_platform.hpp>
#include <godot_cpp/classes/editor_export_platform_extension.hpp>
#include <godot_cpp/classes/editor_export_plugin.hpp>
#include <godot_cpp/classes/editor_export_preset.hpp>

namespace godot {
class EditorPlugin;
}

namespace xo {

class XoExportProbe : public godot::EditorExportPlugin {
    GDCLASS(XoExportProbe, godot::EditorExportPlugin)

public:
    godot::String _get_name() const override;
    bool _should_update_export_options(const godot::Ref<godot::EditorExportPlatform> &platform) const override;

protected:
    static void _bind_methods() {}
};

/// A platform with no presets. Adding and removing it makes the editor load
/// export_presets.cfg again.
class XoReloadPlatform : public godot::EditorExportPlatformExtension {
    GDCLASS(XoReloadPlatform, godot::EditorExportPlatformExtension)

public:
    godot::String _get_name() const override;
    godot::String _get_os_name() const override;
    godot::Ref<godot::Texture2D> _get_logo() const override;
    godot::PackedStringArray _get_platform_features() const override;
    godot::PackedStringArray _get_preset_features(const godot::Ref<godot::EditorExportPreset> &preset) const override;
    godot::PackedStringArray _get_binary_extensions(const godot::Ref<godot::EditorExportPreset> &preset) const override;

protected:
    static void _bind_methods() {}
};

struct ExportPlatformRef {
    std::string name;    // the name in export_presets.cfg, for example "Windows Desktop"
    std::string os_name; // get_os_name()
    godot::Ref<godot::EditorExportPlatform> platform;
};

struct ExportPresetRef {
    std::string platform_name;
    std::string name;
    std::int64_t index = 0; // the position in export_presets.cfg
    godot::Ref<godot::EditorExportPlatform> platform;
    godot::Ref<godot::EditorExportPreset> preset;
};

namespace export_bridge {

/// Registers the probe. Call from the editor plugin's _enter_tree.
void attach(godot::EditorPlugin *plugin);
void detach(godot::EditorPlugin *plugin);

/// Called by the probe.
void note_platform(const godot::Ref<godot::EditorExportPlatform> &platform);

/// The platforms seen so far, sorted by name. Empty until the editor's first
/// frame after attach().
std::vector<ExportPlatformRef> platforms();
const ExportPlatformRef *find_platform(const std::string &name);

/// The presets in the order of export_presets.cfg.
std::vector<ExportPresetRef> presets();
/// Fails with "Export preset not found" when there is no such preset.
ExportPresetRef require_preset(const std::string &platform, const std::string &preset);
std::optional<ExportPresetRef> find_preset(const std::string &platform, const std::string &preset);

/// Writes the pending preset changes to export_presets.cfg now, instead of
/// when the editor's save timer ends. Returns false when nothing was pending.
bool flush();
/// Starts the editor's save timer and flushes, so the file is written even
/// when nothing changed.
void save();

/// Changes export_presets.cfg (after a flush) and makes the editor load it
/// again. The reload happens on a later frame; see reloaded().
void edit_config(const std::function<void(godot::Ref<godot::ConfigFile> &)> &edit);
/// True when no reload is pending.
bool reloaded();

/// True when Godot keeps the runnable presets in their own section (4.7+).
bool runnable_section_format();

} // namespace export_bridge

} // namespace xo
