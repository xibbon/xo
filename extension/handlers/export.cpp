// export requests (port of the export cases in Xogot/Mac/XogotRemoteControl.swift
// and Xogot/Support/ExportCoordinator.swift) on the public export API.
//
// export_bridge.hpp explains how the platforms and presets are found. Preset
// options change on the live preset. Other preset changes go through
// export_presets.cfg and a reload, so those replies come a few frames later.
// Exports run in the editor process, the same as the Export dialog, and block
// the editor until they end. The stock editor has no API for one-click deploy
// (run options), for export progress, or to cancel an export.
#include <algorithm>
#include <set>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_paths.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>

#include "../editor_util.hpp"
#include "../export_bridge.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

const char *kRunnableSection = "runnable_presets";
constexpr std::int64_t kErrInvalidParameter = 31; // Godot ERR_INVALID_PARAMETER
constexpr std::int64_t kErrAlreadyExists = 32;    // Godot ERR_ALREADY_EXISTS
constexpr std::int64_t kErrFileNotFound = 7;      // Godot ERR_FILE_NOT_FOUND
constexpr std::int64_t kErrUnconfigured = 3;      // Godot ERR_UNCONFIGURED
constexpr std::int64_t kErrUnavailable = 2;       // Godot ERR_UNAVAILABLE
constexpr std::int64_t kReloadTimeoutMsec = 5000;

XoEditorPlugin *g_plugin = nullptr;

// EditorExportPlatform::ExportMessageType
constexpr std::int64_t kMessageWarning = 2;
constexpr std::int64_t kMessageError = 3;

const std::vector<std::string> kExportFilters = {"all_resources", "scenes", "resources", "exclude", "customized"};
const std::vector<std::string> kScriptModes = {"text", "binary_tokens", "binary_tokens_compressed"};

std::string name_at(const std::vector<std::string> &names, std::int64_t index) {
    return index >= 0 && index < std::int64_t(names.size()) ? names[std::size_t(index)] : "";
}

proto::ExportPresetIdentity identity_of(const ExportPresetRef &ref) { return {ref.platform_name, ref.name}; }

proto::ExportPresetInfo preset_info(const ExportPresetRef &ref) {
    proto::ExportPresetInfo info;
    info.identity = identity_of(ref);
    info.index = ref.index;
    info.export_path = to_std(ref.preset->get_export_path());
    info.runnable = ref.preset->is_runnable();
    info.dedicated_server = ref.preset->is_dedicated_server();
    info.custom_features = to_std(ref.preset->get_custom_features());
    return info;
}

/// The messages that the platform collected in its last export.
std::vector<proto::ExportMessage> platform_messages(const Ref<EditorExportPlatform> &platform) {
    std::vector<proto::ExportMessage> out;
    for (int32_t i = 0; i < platform->get_message_count(); ++i) {
        proto::ExportMessage m;
        m.severity = int64_t(platform->get_message_type(i));
        m.category = to_std(platform->get_message_category(i));
        m.text = to_std(platform->get_message_text(i));
        out.push_back(m);
    }
    return out;
}

proto::ExportMessage message(std::int64_t severity, const std::string &category, const std::string &text) {
    proto::ExportMessage m;
    m.severity = severity;
    m.category = category;
    m.text = text;
    return m;
}

bool is_debug(const std::string &configuration) {
    if (configuration == "debug")
        return true;
    if (configuration.empty() || configuration == "release")
        return false;
    throw RpcError(err::InvalidParams, "configuration must be debug or release, not '" + configuration + "'");
}

std::string option_string(const Ref<EditorExportPreset> &preset, const char *name) {
    const Variant v = preset->get(name);
    return v.get_type() == Variant::NIL ? "" : to_std(String(v));
}

bool option_bool(const Ref<EditorExportPreset> &preset, const char *name) {
    const Variant v = preset->get(name);
    return v.get_type() == Variant::BOOL && bool(v);
}

std::string version_string() {
    const Dictionary v = Engine::get_singleton()->get_version_info();
    return to_std(String(v.get("major", 4))) + "." + to_std(String(v.get("minor", 0))) +
           (int64_t(v.get("patch", 0)) > 0 ? "." + to_std(String(v.get("patch", 0))) : "");
}

/// The folder name of the official templates, for example "4.7.stable".
std::string template_version() {
    const Dictionary v = Engine::get_singleton()->get_version_info();
    return version_string() + "." + to_std(String(v.get("status", "stable")));
}

std::string templates_directory() {
    return to_std(EditorInterface::get_singleton()->get_editor_paths()->get_data_dir()) + "/export_templates";
}

/// The official template file that an export of this preset needs, or "" when
/// the platform uses no single template file (or an unknown one).
std::string template_file(const ExportPresetRef &ref, bool debug) {
    const std::string cfg = debug ? "debug" : "release";
    const std::string arch = option_string(ref.preset, "binary_format/architecture");
    const std::string &p = ref.platform_name;
    if (p == "Windows Desktop")
        return "windows_" + cfg + "_" + (arch.empty() ? "x86_64" : arch) + ".exe";
    if (p == "Linux")
        return "linux_" + cfg + "." + (arch.empty() ? "x86_64" : arch);
    if (p == "macOS")
        return "macos.zip";
    if (p == "iOS")
        return "ios.zip";
    if (p == "visionOS")
        return "visionos.zip";
    if (p == "Web") {
        std::string name = "web";
        if (option_bool(ref.preset, "variant/extensions_support"))
            name += "_dlink";
        if (!option_bool(ref.preset, "variant/thread_support"))
            name += "_nothreads";
        return name + "_" + cfg + ".zip";
    }
    if (p == "Android")
        return option_bool(ref.preset, "gradle_build/use_gradle_build") ? "" : "android_" + cfg + ".apk";
    return "";
}

struct TemplateCheck {
    bool missing = false;
    std::vector<proto::ExportMessage> messages;
};

/// The part of EditorExportPlatform::can_export that the public API allows:
/// the custom template, or the official template, must exist.
TemplateCheck check_templates(const ExportPresetRef &ref, bool debug) {
    TemplateCheck check;
    const std::string custom = option_string(ref.preset, debug ? "custom_template/debug" : "custom_template/release");
    if (!custom.empty()) {
        if (!FileAccess::file_exists(to_godot(custom))) {
            check.missing = true;
            check.messages.push_back(
                message(kMessageError, "Export", "Custom " + std::string(debug ? "debug" : "release") +
                                                     " template not found: " + custom));
        }
        return check;
    }
    if (ref.platform_name == "Android" && option_bool(ref.preset, "gradle_build/use_gradle_build")) {
        if (!DirAccess::dir_exists_absolute("res://android/build")) {
            check.missing = true;
            check.messages.push_back(
                message(kMessageError, "Export", "The Android build template is not installed in the project."));
        }
        return check;
    }
    const std::string file = template_file(ref, debug);
    if (file.empty())
        return check;
    const Dictionary found = ref.platform->find_export_template(to_godot(file));
    if (int64_t(found.get("result", int64_t(FAILED))) != int64_t(OK)) {
        check.missing = true;
        std::string text = to_std(String(found.get("error_string", "")));
        if (text.empty())
            text = "No export template found at the expected path: " + templates_directory() + "/" +
                   template_version() + "/" + file;
        check.messages.push_back(message(kMessageError, "Export", trim(text)));
    }
    return check;
}

proto::ExportValidationResult validate(const ExportPresetRef &ref, const std::string &configuration) {
    const bool debug = is_debug(configuration);
    proto::ExportValidationResult r;
    r.identity = identity_of(ref);
    r.configuration = configuration.empty() ? "release" : configuration;
    const TemplateCheck check = check_templates(ref, debug);
    r.missing_templates = check.missing;
    r.messages = check.messages;
    if (ref.preset->get_export_path().is_empty())
        r.messages.push_back(message(kMessageWarning, "Export", "The preset has no export path."));
    for (const auto &m : r.messages) {
        if (m.severity >= kMessageError)
            r.explanation += m.text + "\n";
    }
    r.valid = r.explanation.empty();
    r.error_code = r.valid ? 0 : (check.missing ? kErrFileNotFound : kErrUnconfigured);
    return r;
}

// ---------------------------------------------------------------------------
// export_presets.cfg

/// One preset in export_presets.cfg: its [preset.N] and [preset.N.options] keys.
struct PresetEntry {
    Dictionary main;
    Dictionary options;
    std::string platform() const { return to_std(String(main.get("platform", ""))); }
    std::string name() const { return to_std(String(main.get("name", ""))); }
};

Dictionary section_values(const Ref<ConfigFile> &cfg, const String &section) {
    Dictionary d;
    if (!cfg->has_section(section))
        return d;
    const PackedStringArray keys = cfg->get_section_keys(section);
    for (int64_t i = 0; i < keys.size(); ++i)
        d[keys[i]] = cfg->get_value(section, keys[i]);
    return d;
}

String preset_section(std::size_t index) { return "preset." + String::num_int64(int64_t(index)); }

std::vector<PresetEntry> read_entries(const Ref<ConfigFile> &cfg) {
    std::vector<PresetEntry> out;
    for (std::size_t i = 0;; ++i) {
        const String section = preset_section(i);
        if (!cfg->has_section(section))
            break;
        out.push_back({section_values(cfg, section), section_values(cfg, section + String(".options"))});
    }
    return out;
}

void write_entries(Ref<ConfigFile> &cfg, const std::vector<PresetEntry> &entries) {
    for (std::size_t i = 0; cfg->has_section(preset_section(i)); ++i) {
        cfg->erase_section(preset_section(i));
        if (cfg->has_section(preset_section(i) + String(".options")))
            cfg->erase_section(preset_section(i) + String(".options"));
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const Array main_keys = entries[i].main.keys();
        for (int64_t k = 0; k < main_keys.size(); ++k)
            cfg->set_value(preset_section(i), main_keys[k], entries[i].main[main_keys[k]]);
        const String options = preset_section(i) + String(".options");
        const Array option_keys = entries[i].options.keys();
        for (int64_t k = 0; k < option_keys.size(); ++k)
            cfg->set_value(options, option_keys[k], entries[i].options[option_keys[k]]);
    }
}

int find_entry(const std::vector<PresetEntry> &entries, const std::string &platform, const std::string &name) {
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].platform() == platform && entries[i].name() == name)
            return int(i);
    }
    return -1;
}

bool name_taken(const std::vector<PresetEntry> &entries, const std::string &name) {
    return std::any_of(entries.begin(), entries.end(), [&](const auto &e) { return e.name() == name; });
}

std::string runnable_name(const Ref<ConfigFile> &cfg, const std::vector<PresetEntry> &entries,
                          const std::string &platform) {
    if (cfg->has_section_key(kRunnableSection, to_godot(platform)))
        return to_std(String(cfg->get_value(kRunnableSection, to_godot(platform))));
    for (const auto &e : entries) {
        if (e.platform() == platform && bool(e.main.get("runnable", false)))
            return e.name();
    }
    return "";
}

/// Makes `name` the runnable preset of the platform, or clears it when empty.
void set_runnable(Ref<ConfigFile> &cfg, std::vector<PresetEntry> &entries, const std::string &platform,
                  const std::string &name) {
    const bool section_format = export_bridge::runnable_section_format();
    for (auto &e : entries) {
        if (e.platform() != platform)
            continue;
        if (section_format)
            e.main.erase("runnable");
        else
            e.main["runnable"] = e.name() == name;
    }
    if (!section_format)
        return;
    if (!name.empty())
        cfg->set_value(kRunnableSection, to_godot(platform), to_godot(name));
    else if (cfg->has_section_key(kRunnableSection, to_godot(platform)))
        cfg->erase_section_key(kRunnableSection, to_godot(platform));
}

/// Waits until the editor loaded export_presets.cfg again, then replies with
/// the preset that has this identity (or with no preset).
void reply_after_reload(proto::ExportMutationResult result, std::optional<proto::ExportPresetIdentity> identity,
                        const Reply &reply) {
    const std::uint64_t deadline = Time::get_singleton()->get_ticks_msec() + kReloadTimeoutMsec;
    auto finish = [result, identity, reply]() mutable {
        if (identity) {
            if (auto ref = export_bridge::find_preset(identity->platform_name, identity->preset_name))
                result.preset = preset_info(*ref);
        }
        reply.ok(json(result));
    };
    if (g_plugin != nullptr) {
        g_plugin->dispatcher().add_poller([finish, deadline]() mutable {
            if (!export_bridge::reloaded() && Time::get_singleton()->get_ticks_msec() < deadline)
                return false;
            finish();
            return true;
        });
    } else {
        finish();
    }
}

proto::ExportMutationResult mutation(const std::string &action, std::int64_t error_code) {
    proto::ExportMutationResult r;
    r.action = action;
    r.error_code = error_code;
    return r;
}

// ---------------------------------------------------------------------------
// Read handlers

proto::ExportInfoResult export_info() {
    proto::ExportInfoResult r;
    r.available = !export_bridge::platforms().empty();
    r.api_version = 1;
    r.runnable_storage = export_bridge::runnable_section_format() ? "runnable_presets" : "preset";
    r.can_suppress_export_notifications = false;
    r.patch_base_extensions = {"pck", "zip"};
    r.has_apple_camera_module = false;
    r.has_engine_template_range_download = false;
    r.common_preset_settings_api = 1;
    r.template_engine_version = template_version();
    r.templates_directory = templates_directory();
    return r;
}

std::vector<proto::ExportPlatformInfo> platform_list() {
    const auto presets = export_bridge::presets();
    std::vector<proto::ExportPlatformInfo> out;
    for (const auto &p : export_bridge::platforms()) {
        proto::ExportPlatformInfo info;
        info.name = p.name;
        info.operating_system_name = p.os_name;
        info.run_option_count = 0; // the options of one-click deploy are not in the public API
        for (const auto &ref : presets) {
            if (ref.platform_name == p.name && ref.preset->is_runnable())
                info.runnable_preset_name = ref.name;
        }
        out.push_back(info);
    }
    return out;
}

std::vector<proto::ExportPresetInfo> preset_list() {
    std::vector<proto::ExportPresetInfo> out;
    for (const auto &ref : export_bridge::presets())
        out.push_back(preset_info(ref));
    return out;
}

std::vector<proto::ExportOptionInfo> preset_options(const proto::ExportPresetIdentity &id) {
    const ExportPresetRef ref = export_bridge::require_preset(id.platform_name, id.preset_name);
    std::vector<proto::ExportOptionInfo> out;
    std::set<std::string> seen;
    // The visible options, with their types and hints, in the dialog's order.
    const TypedArray<Dictionary> props = ref.preset->get_property_list();
    for (int64_t i = 0; i < props.size(); ++i) {
        const Dictionary d = props[i];
        const int64_t usage = d.get("usage", 0);
        const std::string name = to_std(String(d.get("name", "")));
        if (name.empty() || name == "script" ||
            (usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP)) ||
            !ref.preset->has(to_godot(name)) || !seen.insert(name).second)
            continue;
        proto::ExportOptionInfo o;
        o.name = name;
        o.value = variant_text(ref.preset->get(to_godot(name)));
        o.value_type = to_std(Variant::get_type_name(Variant::Type(int64_t(d.get("type", 0)))));
        o.hint = d.get("hint", 0);
        o.hint_string = to_std(String(d.get("hint_string", "")));
        o.visible = true;
        out.push_back(o);
    }
    // Options that are hidden in this configuration are in the file only.
    Ref<ConfigFile> cfg;
    cfg.instantiate();
    if (cfg->load("res://export_presets.cfg") == OK) {
        const auto entries = read_entries(cfg);
        const int index = find_entry(entries, id.platform_name, id.preset_name);
        if (index >= 0) {
            std::vector<std::string> hidden;
            const Array keys = entries[std::size_t(index)].options.keys();
            for (int64_t i = 0; i < keys.size(); ++i) {
                const std::string name = to_std(String(keys[i]));
                if (!seen.count(name) && ref.preset->has(to_godot(name)))
                    hidden.push_back(name);
            }
            std::sort(hidden.begin(), hidden.end());
            for (const auto &name : hidden) {
                const Variant value = ref.preset->get(to_godot(name));
                proto::ExportOptionInfo o;
                o.name = name;
                o.value = variant_text(value);
                o.value_type = to_std(Variant::get_type_name(value.get_type()));
                o.visible = false;
                out.push_back(o);
            }
        }
    }
    return out;
}

proto::ExportPresetCommonSettings common_settings(const proto::ExportPresetIdentity &id) {
    const ExportPresetRef ref = export_bridge::require_preset(id.platform_name, id.preset_name);
    const Ref<EditorExportPreset> &p = ref.preset;
    proto::ExportPresetCommonSettings r;
    r.schema_version = 1;
    r.identity = identity_of(ref);

    const int64_t filter = int64_t(p->get_export_filter());
    r.resources.raw_export_mode = filter;
    r.resources.export_mode = name_at(kExportFilters, filter);
    r.resources.dedicated_server = p->is_dedicated_server();
    if (filter == EditorExportPreset::EXPORT_SELECTED_SCENES || filter == EditorExportPreset::EXPORT_SELECTED_RESOURCES ||
        filter == EditorExportPreset::EXCLUDE_SELECTED_RESOURCES) {
        const PackedStringArray files = p->get_files_to_export();
        for (int64_t i = 0; i < files.size(); ++i)
            r.resources.selected_files.push_back(to_std(files[i]));
    }
    const Dictionary customized = p->get_customized_files();
    const Array customized_keys = customized.keys();
    for (int64_t i = 0; i < customized_keys.size(); ++i)
        r.resources.customized_files[to_std(String(customized_keys[i]))] = to_std(String(customized[customized_keys[i]]));
    r.resources.include_filter = to_std(p->get_include_filter());
    r.resources.exclude_filter = to_std(p->get_exclude_filter());

    const PackedStringArray patches = p->get_patches();
    for (int64_t i = 0; i < patches.size(); ++i)
        r.patching.base_packs.push_back(to_std(patches[i]));
    // The delta patch settings (4.6+) and the seed have no getter; they come
    // from the file, with Godot's defaults.
    Dictionary main;
    Ref<ConfigFile> cfg;
    cfg.instantiate();
    if (cfg->load("res://export_presets.cfg") == OK) {
        const auto entries = read_entries(cfg);
        const int index = find_entry(entries, id.platform_name, id.preset_name);
        if (index >= 0)
            main = entries[std::size_t(index)].main;
    }
    r.patching.delta_enabled = main.get("patch_delta_encoding", false);
    r.patching.delta_zstd_level = main.get("patch_delta_compression_level_zstd", 19);
    r.patching.delta_min_reduction = main.get("patch_delta_min_reduction", 0.1);
    r.patching.delta_include_filter = to_std(String(main.get("patch_delta_include_filters", "*")));
    r.patching.delta_exclude_filter = to_std(String(main.get("patch_delta_exclude_filters", "")));

    r.features.custom_features = to_std(p->get_custom_features());

    r.encryption.encrypt_pck = p->get_encrypt_pck();
    r.encryption.encrypt_directory = p->get_encrypt_directory();
    r.encryption.include_filter = to_std(p->get_encryption_in_filter());
    r.encryption.exclude_filter = to_std(p->get_encryption_ex_filter());
    r.encryption.seed = to_std(String(main.get("seed", 0)));
    r.encryption.key_state = p->get_encryption_key().is_empty() ? "missing" : "present";

    const int64_t script_mode = p->get_script_export_mode();
    r.scripts.raw_export_mode = script_mode;
    r.scripts.export_mode = name_at(kScriptModes, script_mode);
    return r;
}

std::vector<std::string> split_features(const std::string &text) {
    std::vector<std::string> out;
    std::string item;
    for (char c : text + ",") {
        if (c != ',') {
            item += c;
            continue;
        }
        item = trim(item);
        if (!item.empty() && std::find(out.begin(), out.end(), item) == out.end())
            out.push_back(item);
        item.clear();
    }
    return out;
}

/// The feature tags of an export. get_platform_features and
/// get_preset_features are not bound, so the platform part comes from the
/// same rules as the built-in platforms: the OS, "pc" or "mobile" or "web",
/// the architecture and the texture formats.
proto::ExportEffectiveFeatures effective_features(const proto::ExportEffectiveFeaturesRequest &req) {
    const ExportPresetRef ref = export_bridge::require_preset(req.identity.platform_name, req.identity.preset_name);
    const bool debug = is_debug(req.configuration);
    std::vector<std::string> saved;
    auto add = [](std::vector<std::string> &list, const std::string &f) {
        if (!f.empty() && std::find(list.begin(), list.end(), f) == list.end())
            list.push_back(f);
    };
    const std::string &p = ref.platform_name;
    if (p == "Windows Desktop" || p == "Linux" || p == "macOS")
        add(saved, "pc");
    if (p == "Android" || p == "iOS")
        add(saved, "mobile");
    if (p == "Web")
        add(saved, "web");
    std::string os = to_std(ref.platform->get_os_name().to_lower());
    if (p == "Linux")
        os = "linuxbsd";
    add(saved, os);
    if (p == "Linux")
        add(saved, "linux");
    add(saved, option_string(ref.preset, "binary_format/architecture"));
    if (option_bool(ref.preset, "texture_format/s3tc_bptc")) {
        add(saved, "s3tc");
        add(saved, "bptc");
    }
    if (option_bool(ref.preset, "texture_format/etc2_astc")) {
        add(saved, "etc2");
        add(saved, "astc");
    }
    if (ref.preset->is_dedicated_server())
        add(saved, "dedicated_server");
    for (const auto &f : split_features(to_std(ref.preset->get_custom_features())))
        add(saved, f);

    std::vector<std::string> export_only;
    add(export_only, "template");
    add(export_only, debug ? "debug" : "release");
    add(export_only, debug ? "template_debug" : "template_release");
    for (const auto &f : req.transient_features)
        add(export_only, trim(f));

    proto::ExportEffectiveFeatures r;
    r.identity = identity_of(ref);
    r.saved_effective_features = saved;
    r.export_only_features = export_only;
    return r;
}

// ---------------------------------------------------------------------------
// Export

std::string extension_of(const std::string &path) {
    const auto dot = path.rfind('.');
    const auto slash = path.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return "";
    return to_std(to_godot(path.substr(dot)).to_lower());
}

struct KindRule {
    const char *platform; // nullptr: any platform
    std::vector<std::string> extensions;
};

/// The platform and the file extensions of each output kind.
const std::map<std::string, KindRule> &kind_rules() {
    static const std::map<std::string, KindRule> rules = {
        {"project", {nullptr, {}}},
        {"pack", {nullptr, {".pck"}}},
        {"zip", {nullptr, {".zip"}}},
        {"patch", {nullptr, {".pck", ".zip"}}},
        {"macos-app", {"macOS", {".app"}}},
        {"macos-disk-image", {"macOS", {".dmg"}}},
        {"macos-archive", {"macOS", {".zip"}}},
        {"web-site", {"Web", {".html"}}},
        {"windows-archive", {"Windows Desktop", {".zip"}}},
        {"linux-archive", {"Linux", {".zip"}}},
        {"android-apk", {"Android", {".apk"}}},
        {"android-app-bundle", {"Android", {".aab"}}},
    };
    return rules;
}

std::string absolute_output(const std::string &path) {
    if (path.empty())
        throw RpcError(err::InvalidParams, "output_path may not be empty");
    const String p = to_godot(path);
    if (p.is_absolute_path() && !p.begins_with("res://") && !p.begins_with("user://"))
        return path;
    const String base = ProjectSettings::get_singleton()->globalize_path("res://");
    return to_std(p.begins_with("res://") || p.begins_with("user://") ? ProjectSettings::get_singleton()->globalize_path(p)
                                                                       : base.path_join(p));
}

proto::ExportExecutionResult execute(const proto::ExportExecuteRequest &req) {
    const ExportPresetRef ref = export_bridge::require_preset(req.identity.platform_name, req.identity.preset_name);
    const bool debug = is_debug(req.configuration);
    proto::ExportExecutionResult r;
    r.identity = identity_of(ref);
    r.configuration = req.configuration.empty() ? "release" : req.configuration;
    r.output_kind = req.output_kind.empty() ? "project" : req.output_kind;

    if (r.output_kind == "apple-archive") {
        r.unsupported_capability = "apple-archive";
        r.error_code = kErrUnavailable;
        r.messages.push_back(message(kMessageError, "Export", "Apple archive export is not available in stock Godot."));
        return r;
    }
    const auto rule = kind_rules().find(r.output_kind);
    if (rule == kind_rules().end())
        throw RpcError(err::InvalidParams, "Unknown output kind: " + r.output_kind);
    if (rule->second.platform != nullptr && ref.platform_name != rule->second.platform)
        fail("Output kind " + r.output_kind + " needs a " + rule->second.platform + " preset");
    const std::string output = absolute_output(req.output_path);
    const std::string ext = extension_of(output);
    const auto &exts = rule->second.extensions;
    if (!exts.empty() && std::find(exts.begin(), exts.end(), ext) == exts.end()) {
        std::string list;
        for (const auto &e : exts)
            list += (list.empty() ? "" : " or ") + e;
        fail("Output kind " + r.output_kind + " needs a path that ends in " + list);
    }
    if (r.output_kind == "patch" && req.base_packs.empty())
        throw RpcError(err::InvalidParams, "A patch export needs at least one base pack");
    if (r.output_kind != "patch" && !req.base_packs.empty())
        throw RpcError(err::InvalidParams, "base_packs apply only to the patch output kind");

    const bool needs_template = r.output_kind != "pack" && r.output_kind != "zip" && r.output_kind != "patch";
    if (needs_template) {
        const TemplateCheck check = check_templates(ref, debug);
        if (check.missing) {
            r.missing_templates = true;
            r.error_code = kErrFileNotFound;
            r.messages = check.messages;
            return r;
        }
    }

    const String out = to_godot(output);
    const Error dir_error = DirAccess::make_dir_recursive_absolute(out.get_base_dir());
    if (dir_error != OK && dir_error != ERR_ALREADY_EXISTS)
        fail("Cannot create the output folder " + to_std(out.get_base_dir()));

    const Ref<EditorExportPlatform> &platform = ref.platform;
    const BitField<EditorExportPlatform::DebugFlags> flags(req.debug_flags);
    PackedStringArray patches;
    for (const auto &pack : req.base_packs)
        patches.push_back(to_godot(absolute_output(pack)));

    platform->clear_messages();
    Error error = OK;
    if (r.output_kind == "pack")
        error = platform->export_pack(ref.preset, debug, out, flags);
    else if (r.output_kind == "zip")
        error = platform->export_zip(ref.preset, debug, out, flags);
    else if (r.output_kind == "patch")
        error = ext == ".zip" ? platform->export_zip_patch(ref.preset, debug, out, patches, flags)
                              : platform->export_pack_patch(ref.preset, debug, out, patches, flags);
    else
        error = platform->export_project(ref.preset, debug, out, flags);

    r.messages = platform_messages(platform);
    r.error_code = int64_t(error);
    r.succeeded = error == OK;
    if (r.succeeded)
        r.output_path = output;
    return r;
}

// ---------------------------------------------------------------------------
// Mutations

void preset_add(const proto::ExportPresetAddRequest &req, const Reply &reply) {
    const std::string platform = trim(req.platform_name);
    if (platform.empty())
        fail("Platform name may not be empty.");
    const ExportPlatformRef *p = export_bridge::find_platform(platform);
    if (p == nullptr) {
        reply.ok(json(mutation("add", 1)));
        return;
    }
    std::string name = platform;
    export_bridge::edit_config([&](Ref<ConfigFile> &cfg) {
        auto entries = read_entries(cfg);
        for (int attempt = 2; name_taken(entries, name); ++attempt)
            name = platform + " " + std::to_string(attempt);
        PresetEntry e;
        e.main["name"] = to_godot(name);
        e.main["platform"] = to_godot(platform);
        e.main["runnable"] = false;
        e.main["dedicated_server"] = false;
        e.main["custom_features"] = "";
        e.main["export_filter"] = "all_resources";
        e.main["include_filter"] = "";
        e.main["exclude_filter"] = "";
        e.main["export_path"] = "";
        // Godot's load_config needs the options section, and a ConfigFile
        // cannot keep an empty one. Every built-in platform has these two
        // options, and "" is their default.
        e.options["custom_template/debug"] = "";
        e.options["custom_template/release"] = "";
        const bool make_runnable = runnable_name(cfg, entries, platform).empty();
        entries.push_back(e);
        if (make_runnable)
            set_runnable(cfg, entries, platform, name);
        else if (export_bridge::runnable_section_format())
            entries.back().main.erase("runnable");
        write_entries(cfg, entries);
    });
    reply_after_reload(mutation("add", 0), proto::ExportPresetIdentity{platform, name}, reply);
}

void preset_duplicate(const proto::ExportPresetIdentity &id, const Reply &reply) {
    if (!export_bridge::find_preset(id.platform_name, id.preset_name)) {
        reply.ok(json(mutation("duplicate", 1)));
        return;
    }
    std::string name = id.preset_name + " (copy)";
    export_bridge::edit_config([&](Ref<ConfigFile> &cfg) {
        auto entries = read_entries(cfg);
        const int index = find_entry(entries, id.platform_name, id.preset_name);
        if (index < 0)
            fail("Export preset not found in export_presets.cfg: " + id.platform_name + " / " + id.preset_name);
        while (name_taken(entries, name))
            name += " (copy)";
        PresetEntry copy{entries[std::size_t(index)].main.duplicate(true),
                         entries[std::size_t(index)].options.duplicate(true)};
        copy.main["name"] = to_godot(name);
        const bool make_runnable = runnable_name(cfg, entries, id.platform_name).empty();
        copy.main["runnable"] = false;
        if (export_bridge::runnable_section_format())
            copy.main.erase("runnable");
        entries.push_back(copy);
        if (make_runnable)
            set_runnable(cfg, entries, id.platform_name, name);
        write_entries(cfg, entries);
    });
    reply_after_reload(mutation("duplicate", 0), proto::ExportPresetIdentity{id.platform_name, name}, reply);
}

void preset_remove(const proto::ExportPresetIdentity &id, const Reply &reply) {
    if (!export_bridge::find_preset(id.platform_name, id.preset_name)) {
        reply.ok(json(mutation("remove", kErrInvalidParameter)));
        return;
    }
    export_bridge::edit_config([&](Ref<ConfigFile> &cfg) {
        auto entries = read_entries(cfg);
        const int index = find_entry(entries, id.platform_name, id.preset_name);
        if (index < 0)
            return;
        const bool was_runnable = runnable_name(cfg, entries, id.platform_name) == id.preset_name;
        entries.erase(entries.begin() + index);
        if (was_runnable)
            set_runnable(cfg, entries, id.platform_name, "");
        write_entries(cfg, entries);
    });
    reply_after_reload(mutation("remove", 0), std::nullopt, reply);
}

void preset_set_metadata(const proto::ExportPresetMetadataRequest &req, const Reply &reply) {
    const auto &id = req.identity;
    if (!export_bridge::find_preset(id.platform_name, id.preset_name)) {
        reply.ok(json(mutation("set_metadata", kErrInvalidParameter)));
        return;
    }
    std::string new_name = id.preset_name;
    if (req.name) {
        new_name = trim(*req.name);
        if (new_name.empty())
            fail("Preset name may not be empty.");
    }
    if (req.export_filter && (*req.export_filter < 0 || *req.export_filter >= std::int64_t(kExportFilters.size())))
        fail("export_filter must be 0 (all_resources), 1 (scenes), 2 (resources), 3 (exclude) or 4 (customized)");
    std::int64_t error = 0;
    export_bridge::edit_config([&](Ref<ConfigFile> &cfg) {
        auto entries = read_entries(cfg);
        const int index = find_entry(entries, id.platform_name, id.preset_name);
        if (index < 0) {
            error = kErrInvalidParameter;
            return;
        }
        if (new_name != id.preset_name && name_taken(entries, new_name)) {
            error = kErrAlreadyExists;
            return;
        }
        Dictionary &main = entries[std::size_t(index)].main;
        if (new_name != id.preset_name) {
            main["name"] = to_godot(new_name);
            if (runnable_name(cfg, entries, id.platform_name) == id.preset_name && export_bridge::runnable_section_format())
                cfg->set_value(kRunnableSection, to_godot(id.platform_name), to_godot(new_name));
        }
        if (req.export_path)
            main["export_path"] = to_godot(*req.export_path);
        if (req.dedicated_server)
            main["dedicated_server"] = *req.dedicated_server;
        if (req.custom_features)
            main["custom_features"] = to_godot(*req.custom_features);
        if (req.export_filter) {
            main["export_filter"] = to_godot(kExportFilters[std::size_t(*req.export_filter)]);
            // Godot reads the file list of these filters with no default.
            if (*req.export_filter >= 1 && *req.export_filter <= 3 && !main.has("export_files"))
                main["export_files"] = PackedStringArray();
        }
        if (req.include_filter)
            main["include_filter"] = to_godot(*req.include_filter);
        if (req.exclude_filter)
            main["exclude_filter"] = to_godot(*req.exclude_filter);
        write_entries(cfg, entries);
    });
    if (error != 0) {
        reply.ok(json(mutation("set_metadata", error)));
        return;
    }
    reply_after_reload(mutation("set_metadata", 0), proto::ExportPresetIdentity{id.platform_name, new_name}, reply);
}

void preset_set_runnable(const proto::ExportRunnableSetRequest &req, const Reply &reply) {
    const std::string action = req.preset_name ? "set_runnable" : "clear_runnable";
    if (!export_bridge::find_platform(req.platform_name) ||
        (req.preset_name && !export_bridge::find_preset(req.platform_name, *req.preset_name))) {
        reply.ok(json(mutation(action, kErrInvalidParameter)));
        return;
    }
    export_bridge::edit_config([&](Ref<ConfigFile> &cfg) {
        auto entries = read_entries(cfg);
        set_runnable(cfg, entries, req.platform_name, req.preset_name.value_or(""));
        write_entries(cfg, entries);
    });
    std::optional<proto::ExportPresetIdentity> identity;
    if (req.preset_name)
        identity = proto::ExportPresetIdentity{req.platform_name, *req.preset_name};
    reply_after_reload(mutation(action, 0), identity, reply);
}

proto::ExportMutationResult preset_set_option(const proto::ExportPresetOptionSetRequest &req) {
    if (trim(req.key).empty())
        fail("Option key may not be empty.");
    const Variant value = parse_variant(req.value, "option");
    auto ref = export_bridge::find_preset(req.identity.platform_name, req.identity.preset_name);
    if (!ref || !ref->preset->has(to_godot(req.key)))
        return mutation("set_option", kErrInvalidParameter);
    ref->preset->set(to_godot(req.key), value);
    export_bridge::flush();
    proto::ExportMutationResult r = mutation("set_option", 0);
    r.preset = preset_info(*ref);
    return r;
}

} // namespace

void register_export_handlers(XoEditorPlugin &plugin) {
    g_plugin = &plugin;
    export_bridge::attach(&plugin);
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::exportInfo>([](const proto::Empty &) { return export_info(); });
    d.on<proto::method::exportPlatformList>([](const proto::Empty &) { return platform_list(); });
    d.on<proto::method::exportPresetList>([](const proto::Empty &) { return preset_list(); });
    d.on<proto::method::exportPresetOptions>(preset_options);
    d.on<proto::method::exportPresetCommonSettings>(common_settings);
    d.on<proto::method::exportPresetEffectiveFeatures>(effective_features);
    d.on_async<proto::method::exportPresetAdd>(preset_add);
    d.on_async<proto::method::exportPresetDuplicate>(preset_duplicate);
    d.on_async<proto::method::exportPresetRemove>(preset_remove);
    d.on_async<proto::method::exportPresetSetMetadata>(preset_set_metadata);
    d.on_async<proto::method::exportPresetSetRunnable>(preset_set_runnable);
    d.on<proto::method::exportPresetSetOption>(preset_set_option);
    d.on<proto::method::exportPresetSave>([](const proto::Empty &) {
        export_bridge::save();
        return mutation("save", 0);
    });
    d.on<proto::method::exportValidate>([](const proto::ExportValidationRequest &req) {
        return validate(export_bridge::require_preset(req.identity.platform_name, req.identity.preset_name),
                        req.configuration);
    });
    d.on<proto::method::exportExecute>(execute);
    d.on<proto::method::exportRunOptionList>([](const proto::ExportPresetIdentity &id) {
        export_bridge::require_preset(id.platform_name, id.preset_name);
        return std::vector<proto::ExportRunOptionInfo>{};
    });
    d.on<proto::method::exportRun>([](const proto::ExportRunRequest &req) {
        export_bridge::require_preset(req.identity.platform_name, req.identity.preset_name);
        proto::ExportRunResult r;
        r.identity = req.identity;
        r.device_index = req.device_index;
        r.error_code = kErrUnavailable;
        r.unsupported_capability = "one_click_deploy";
        r.messages.push_back(message(kMessageError, "Run", "One-click deploy is not available through the Godot plugin API."));
        return r;
    });
    d.on<proto::method::exportProgress>([](const proto::Empty &) { return std::vector<proto::ExportProgressInfo>{}; });
    d.on<proto::method::exportCancel>([](const proto::Empty &) { return proto::ExportCancelResult{}; });
}

} // namespace xo
