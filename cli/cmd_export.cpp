// export verbs (port of CommandsXo/xoCmdExport.swift). The Xogot-only verbs
// (template inspect, android-template) are not ported.
#include <filesystem>
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

// An export blocks the editor until it ends, so the reply can take minutes.
constexpr int kExportTimeoutMs = 30 * 60 * 1000;

struct PresetArgs {
    std::string platform;
    std::string preset;
    proto::ExportPresetIdentity identity() const { return {platform, preset}; }
};

void add_preset_options(CLI::App *cmd, PresetArgs &a) {
    cmd->add_option("--platform", a.platform, "Godot export platform name.")->required();
    cmd->add_option("--preset", a.preset, "Godot export preset name.")->required();
}

void check_configuration(const std::string &c) {
    if (c != "debug" && c != "release")
        throw XoError("--configuration must be debug or release", exit_code::Usage);
}

std::string join(const json &list, const std::string &separator, const char *key = nullptr) {
    std::string out;
    for (const auto &item : list) {
        if (!out.empty())
            out += separator;
        out += field_text(key != nullptr ? item.value(key, json("")) : item);
    }
    return out;
}

std::string messages_text(const json &r) { return join(r.value("messages", json::array()), " | ", "text"); }

Fields identity_fields(const json &r) {
    const json id = r.value("identity", json::object());
    return {{"platform", field_text(id.value("platform_name", json("")))},
            {"preset", field_text(id.value("preset_name", json("")))}};
}

Fields append(Fields a, const Fields &b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

/// XogotExportPresetInfo.xoOutputFields.
Fields preset_fields(const json &p) {
    return append(identity_fields(p), fields_of(p, {"index", "export_path", "runnable", "dedicated_server",
                                                   "custom_features"}));
}

/// XogotExportMutationResult.xoOutputFields. A failed mutation exits with 21.
void print_mutation(const json &r) {
    const json preset = r.value("preset", json::object());
    const json id = preset.is_object() ? preset.value("identity", json::object()) : json::object();
    print_object(r, {{"action", field_text(r.value("action", json("")))},
                     {"error_code", field_text(r.value("error_code", json(0)))},
                     {"platform", field_text(id.value("platform_name", json("")))},
                     {"preset", field_text(id.value("preset_name", json("")))},
                     {"warning", field_text(r.value("warning", json("")))}});
    if (r.value("error_code", 0) != 0)
        throw XoError("", exit_code::ExportFailed);
}

std::string absolute(const std::string &path) {
    std::error_code ec;
    const auto p = std::filesystem::absolute(std::filesystem::path(path), ec);
    return ec ? path : p.lexically_normal().string();
}

} // namespace

void add_export_commands(CLI::App &app) {
    auto *exp = app.add_subcommand("export", "Inspect and run the Godot export system.");
    exp->require_subcommand(1);

    exp->add_subcommand("info", "Show export bridge capabilities.")->callback([] {
        const json r = call<proto::method::exportInfo>({});
        const Fields f = append(fields_of(r, {"available", "api_version", "runnable_storage", "filtered_export_cache"}),
                                {{"patch_base_extensions", join(r.value("patch_base_extensions", json::array()), ",")}});
        print_object(r, append(f, fields_of(r, {"common_preset_settings_api", "template_engine_version",
                                                "templates_directory"})));
        if (!r.value("available", false))
            throw XoError("", exit_code::ExportValidationFailed);
    });

    auto *platform = exp->add_subcommand("platform", "Inspect export platforms.");
    platform->require_subcommand(1);
    platform->add_subcommand("list", "List export platforms.")->callback([] {
        const json r = call<proto::method::exportPlatformList>({});
        std::vector<Fields> rows;
        for (const auto &p : r)
            rows.push_back(fields_of(p, {"name", "operating_system_name", "run_option_count", "runnable_preset_name"}));
        print_list(r, rows);
    });

    auto *preset = exp->add_subcommand("preset", "Inspect and change export presets.");
    preset->require_subcommand(1);

    preset->add_subcommand("list", "List export presets.")->callback([] {
        const json r = call<proto::method::exportPresetList>({});
        std::vector<Fields> rows;
        for (const auto &p : r)
            rows.push_back(preset_fields(p));
        print_list(r, rows);
    });

    auto options_args = std::make_shared<PresetArgs>();
    auto *options_cmd = preset->add_subcommand("options", "List all options for one preset.");
    add_preset_options(options_cmd, *options_args);
    options_cmd->callback([options_args] {
        const json r = call<proto::method::exportPresetOptions>(options_args->identity());
        std::vector<Fields> rows;
        for (const auto &o : r)
            rows.push_back(fields_of(o, {"name", "value", "value_type", "visible", "required", "warning"}));
        print_list(r, rows);
    });

    auto common_args = std::make_shared<PresetArgs>();
    auto *common = preset->add_subcommand("common-settings", "Show common settings for one preset.");
    add_preset_options(common, *common_args);
    common->callback([common_args] {
        const json r = call<proto::method::exportPresetCommonSettings>(common_args->identity());
        const json res = r.value("resources", json::object());
        const json patch = r.value("patching", json::object());
        const json enc = r.value("encryption", json::object());
        const json scripts = r.value("scripts", json::object());
        std::string customized;
        const json customized_files = res.value("customized_files", json::object());
        for (const auto &[path, mode] : customized_files.items())
            customized += (customized.empty() ? "" : ",") + path + "=" + field_text(mode);
        Fields f = {{"schema_version", field_text(r.value("schema_version", json(0)))}};
        f = append(f, identity_fields(r));
        f = append(f, {
                          {"resource_export_mode", field_text(res.value("export_mode", json("")))},
                          {"resource_raw_export_mode", field_text(res.value("raw_export_mode", json(0)))},
                          {"resource_dedicated_server", field_text(res.value("dedicated_server", json(false)))},
                          {"resource_selected_files", join(res.value("selected_files", json::array()), ",")},
                          {"resource_customized_files", customized},
                          {"resource_include_filter", field_text(res.value("include_filter", json("")))},
                          {"resource_exclude_filter", field_text(res.value("exclude_filter", json("")))},
                          {"patch_base_packs", join(patch.value("base_packs", json::array()), ",")},
                          {"patch_delta_enabled", field_text(patch.value("delta_enabled", json(false)))},
                          {"patch_delta_zstd_level", field_text(patch.value("delta_zstd_level", json(0)))},
                          {"patch_delta_min_reduction", field_text(patch.value("delta_min_reduction", json(0)))},
                          {"patch_delta_include_filter", field_text(patch.value("delta_include_filter", json("")))},
                          {"patch_delta_exclude_filter", field_text(patch.value("delta_exclude_filter", json("")))},
                          {"custom_features",
                           field_text(r.value("features", json::object()).value("custom_features", json("")))},
                          {"encryption_encrypt_pck", field_text(enc.value("encrypt_pck", json(false)))},
                          {"encryption_encrypt_directory", field_text(enc.value("encrypt_directory", json(false)))},
                          {"encryption_include_filter", field_text(enc.value("include_filter", json("")))},
                          {"encryption_exclude_filter", field_text(enc.value("exclude_filter", json("")))},
                          {"encryption_seed", field_text(enc.value("seed", json("")))},
                          {"encryption_key_state", field_text(enc.value("key_state", json("")))},
                          {"script_export_mode", field_text(scripts.value("export_mode", json("")))},
                          {"script_raw_export_mode", field_text(scripts.value("raw_export_mode", json(0)))},
                      });
        print_object(r, f);
    });

    struct FeatureArgs {
        PresetArgs target;
        std::string configuration = "release";
        std::vector<std::string> transient;
    };
    auto feature_args = std::make_shared<FeatureArgs>();
    auto *features = preset->add_subcommand("features", "Show effective features for one preset.");
    add_preset_options(features, feature_args->target);
    features->add_option("--configuration", feature_args->configuration, "Build configuration: debug or release.")
        ->capture_default_str();
    features->add_option("--transient", feature_args->transient,
                         "Export-only feature. Repeat this option for more features.");
    features->callback([feature_args] {
        check_configuration(feature_args->configuration);
        proto::ExportEffectiveFeaturesRequest req;
        req.identity = feature_args->target.identity();
        req.configuration = feature_args->configuration;
        req.transient_features = feature_args->transient;
        const json r = call<proto::method::exportPresetEffectiveFeatures>(req);
        print_object(r, append(identity_fields(r),
                               {{"saved_effective_features", join(r.value("saved_effective_features", json::array()), ",")},
                                {"export_only_features", join(r.value("export_only_features", json::array()), ",")}}));
    });

    auto add_platform = std::make_shared<std::string>();
    auto *add = preset->add_subcommand("add", "Add a preset for one platform.");
    add->add_option("platform", *add_platform, "Godot export platform name.")->required();
    add->callback([add_platform] {
        proto::ExportPresetAddRequest req;
        req.platform_name = *add_platform;
        print_mutation(call<proto::method::exportPresetAdd>(req));
    });

    auto duplicate_args = std::make_shared<PresetArgs>();
    auto *duplicate = preset->add_subcommand("duplicate", "Duplicate one preset.");
    add_preset_options(duplicate, *duplicate_args);
    duplicate->callback(
        [duplicate_args] { print_mutation(call<proto::method::exportPresetDuplicate>(duplicate_args->identity())); });

    auto remove_args = std::make_shared<PresetArgs>();
    auto *remove = preset->add_subcommand("remove", "Remove one preset.");
    add_preset_options(remove, *remove_args);
    remove->callback(
        [remove_args] { print_mutation(call<proto::method::exportPresetRemove>(remove_args->identity())); });

    struct MetadataArgs {
        PresetArgs target;
        std::optional<std::string> name, export_path, dedicated_server, custom_features, include_filter,
            exclude_filter;
        std::optional<std::int64_t> export_filter;
    };
    auto meta = std::make_shared<MetadataArgs>();
    auto *metadata = preset->add_subcommand("metadata", "Change preset metadata.");
    add_preset_options(metadata, meta->target);
    metadata->add_option("--name", meta->name, "New preset name.");
    metadata->add_option("--export-path", meta->export_path, "New default export path.");
    metadata->add_option("--dedicated-server", meta->dedicated_server, "Set dedicated-server mode to true or false.");
    metadata->add_option("--custom-features", meta->custom_features, "Comma-separated custom features.");
    metadata->add_option("--export-filter", meta->export_filter,
                         "Godot export filter value: 0 all resources, 1 scenes, 2 resources, 3 exclude, 4 customized.");
    metadata->add_option("--include-filter", meta->include_filter, "Resource include filter.");
    metadata->add_option("--exclude-filter", meta->exclude_filter, "Resource exclude filter.");
    metadata->callback([meta] {
        if (!meta->name && !meta->export_path && !meta->dedicated_server && !meta->custom_features &&
            !meta->export_filter && !meta->include_filter && !meta->exclude_filter)
            throw XoError("Provide at least one metadata option.", exit_code::Usage);
        proto::ExportPresetMetadataRequest req;
        req.identity = meta->target.identity();
        req.name = meta->name;
        req.export_path = meta->export_path;
        if (meta->dedicated_server) {
            if (*meta->dedicated_server != "true" && *meta->dedicated_server != "false")
                throw XoError("--dedicated-server must be true or false", exit_code::Usage);
            req.dedicated_server = *meta->dedicated_server == "true";
        }
        req.custom_features = meta->custom_features;
        req.export_filter = meta->export_filter;
        req.include_filter = meta->include_filter;
        req.exclude_filter = meta->exclude_filter;
        print_mutation(call<proto::method::exportPresetSetMetadata>(req));
    });

    struct OptionArgs {
        PresetArgs target;
        std::string key, value;
    };
    auto option_args = std::make_shared<OptionArgs>();
    auto *option = preset->add_subcommand("option", "Set one preset option.");
    add_preset_options(option, option_args->target);
    option->add_option("key", option_args->key, "Godot option key.")->required();
    option->add_option("value", option_args->value, "Godot Variant text. Quote strings as '\"value\"'.")->required();
    option->callback([option_args] {
        proto::ExportPresetOptionSetRequest req;
        req.identity = option_args->target.identity();
        req.key = option_args->key;
        req.value = option_args->value;
        print_mutation(call<proto::method::exportPresetSetOption>(req));
    });

    struct RunnableArgs {
        std::string platform;
        std::optional<std::string> preset;
    };
    auto runnable_args = std::make_shared<RunnableArgs>();
    auto *runnable = preset->add_subcommand(
        "runnable", "Set or clear the runnable preset for one platform. Omit --preset to clear it.");
    runnable->add_option("--platform", runnable_args->platform, "Godot export platform name.")->required();
    runnable->add_option("--preset", runnable_args->preset,
                         "Preset to make runnable. Omit this option to clear the runnable preset.");
    runnable->callback([runnable_args] {
        proto::ExportRunnableSetRequest req;
        req.platform_name = runnable_args->platform;
        req.preset_name = runnable_args->preset;
        print_mutation(call<proto::method::exportPresetSetRunnable>(req));
    });

    preset->add_subcommand("save", "Save all export presets.")->callback([] {
        print_mutation(call<proto::method::exportPresetSave>({}));
    });

    struct ValidateArgs {
        PresetArgs target;
        std::string configuration = "release";
    };
    auto validate_args = std::make_shared<ValidateArgs>();
    auto *validate = exp->add_subcommand("validate", "Validate one preset and configuration.");
    add_preset_options(validate, validate_args->target);
    validate->add_option("--configuration", validate_args->configuration, "Build configuration: debug or release.")
        ->capture_default_str();
    validate->callback([validate_args] {
        check_configuration(validate_args->configuration);
        proto::ExportValidationRequest req;
        req.identity = validate_args->target.identity();
        req.configuration = validate_args->configuration;
        const json r = call<proto::method::exportValidate>(req);
        print_object(r, append(append(identity_fields(r), fields_of(r, {"configuration", "valid", "error_code",
                                                                        "missing_templates", "explanation"})),
                               {{"messages", messages_text(r)}}));
        if (!r.value("valid", false))
            throw XoError("", exit_code::ExportValidationFailed);
    });

    struct ExecuteArgs {
        PresetArgs target;
        std::string output_path;
        std::string kind;
        std::string configuration = "release";
        std::vector<std::string> base_packs;
        std::int64_t debug_flags = 0;
    };
    auto execute_args = std::make_shared<ExecuteArgs>();
    auto *execute = exp->add_subcommand("execute", "Export one preset to a local path.");
    add_preset_options(execute, execute_args->target);
    execute->add_option("output-path", execute_args->output_path,
                        "Output path. Relative paths use the xo working directory.")
        ->required();
    execute->add_option("--kind", execute_args->kind,
                        "Output kind: project, pack, zip, patch, macos-app, macos-disk-image, macos-archive, "
                        "web-site, windows-archive, linux-archive, android-apk, android-app-bundle.")
        ->required();
    execute->add_option("--configuration", execute_args->configuration, "Build configuration: debug or release.")
        ->capture_default_str();
    execute->add_option("--base-pack", execute_args->base_packs,
                        "Base package for a patch export. Repeat for more than one package.");
    execute->add_option("--debug-flags", execute_args->debug_flags, "Godot debug flag bit mask.");
    execute->callback([execute_args] {
        const ExecuteArgs &a = *execute_args;
        check_configuration(a.configuration);
        if (a.kind == "patch" && a.base_packs.empty())
            throw XoError("A patch export needs at least one --base-pack.", exit_code::Usage);
        if (a.kind != "patch" && !a.base_packs.empty())
            throw XoError("--base-pack applies only to --kind patch.", exit_code::Usage);
        proto::ExportExecuteRequest req;
        req.identity = a.target.identity();
        req.configuration = a.configuration;
        req.output_kind = a.kind;
        req.output_path = absolute(a.output_path);
        for (const auto &pack : a.base_packs)
            req.base_packs.push_back(absolute(pack));
        req.debug_flags = a.debug_flags;
        const json r = call<proto::method::exportExecute>(req, std::nullopt,
                                                          std::max(options().timeout_ms, kExportTimeoutMs));
        print_object(r, append(append(identity_fields(r),
                                      fields_of(r, {"configuration", "output_kind", "succeeded", "error_code",
                                                    "missing_templates", "unsupported_capability", "output_path"})),
                               {{"messages", messages_text(r)}}));
        if (!r.value("succeeded", false))
            throw XoError("", exit_code::ExportFailed);
    });

    auto run_options_args = std::make_shared<PresetArgs>();
    auto *run_options = exp->add_subcommand("run-options", "List run destinations for one export preset.");
    add_preset_options(run_options, *run_options_args);
    run_options->callback([run_options_args] {
        const json r = call<proto::method::exportRunOptionList>(run_options_args->identity());
        std::vector<Fields> rows;
        for (const auto &o : r)
            rows.push_back(fields_of(o, {"index", "label", "architecture", "runnable", "tooltip"}));
        print_list(r, rows);
    });

    struct RunArgs {
        PresetArgs target;
        std::int64_t device = 0;
    };
    auto run_args = std::make_shared<RunArgs>();
    auto *run = exp->add_subcommand("run", "Run one export preset on a Godot run destination.");
    add_preset_options(run, run_args->target);
    run->add_option("--device", run_args->device, "Run option index from `xo export run-options`.")->required();
    run->callback([run_args] {
        proto::ExportRunRequest req;
        req.identity = run_args->target.identity();
        req.device_index = run_args->device;
        const json r = call<proto::method::exportRun>(req);
        print_object(r, append(append(identity_fields(r), fields_of(r, {"device_index", "succeeded", "error_code",
                                                                        "missing_templates", "unsupported_capability"})),
                               {{"messages", messages_text(r)}}));
        if (!r.value("succeeded", false))
            throw XoError("", exit_code::ExportFailed);
    });

    exp->add_subcommand("progress", "Show active export progress.")->callback([] {
        const json r = call<proto::method::exportProgress>({});
        std::vector<Fields> rows;
        for (const auto &p : r)
            rows.push_back(
                fields_of(p, {"name", "label", "status", "completed_steps", "total_steps", "cancelable", "canceled"}));
        print_list(r, rows);
    });

    exp->add_subcommand("cancel", "Cancel the active export task.")->callback([] {
        const json r = call<proto::method::exportCancel>({});
        print_object(r, fields_of(r, {"canceled", "task_name"}));
    });
}

} // namespace xo::cli
