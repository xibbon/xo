#include "skill_dialog.hpp"

#include <filesystem>

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_settings.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "config.hpp"
#include "godot_util.hpp"
#include "paths.hpp"

using namespace godot;
namespace fs = std::filesystem;

namespace xo {

namespace {

constexpr const char *kXoPathSetting = "xo/cli/path";

std::string setting_string(const char *name) {
    Ref<EditorSettings> settings = EditorInterface::get_singleton()->get_editor_settings();
    if (settings.is_null())
        return {};
    if (!settings->has_setting(name)) {
        settings->set_setting(name, String());
        settings->set_initial_value(name, String(), false);
    }
    return to_std(String(settings->get_setting(name)));
}

// Returns an explicitly configured xo/cli/path EditorSetting when valid.
fs::path configured_xo() {
    const std::string configured = setting_string(kXoPathSetting);
    if (!configured.empty() && is_executable(u8path(configured)))
        return u8path(configured);
    return {};
}

// Fallback xo executable when the addon does not bundle addons/xo/cli/ and no
// editor setting is configured: the path stored by the CLI, then PATH.
fs::path fallback_xo() {
    if (auto stored = stored_cli_path())
        return *stored;
    return find_on_path("xo").value_or(fs::path());
}

String status_text(const skills::ProbeResult &r) {
    std::string text;
    switch (r.status) {
    case skills::Status::NotInstalled:
        text = "Not installed";
        break;
    case skills::Status::Current:
        text = "Installed";
        break;
    case skills::Status::Outdated:
        text = "Update available (installed " + r.installed_version + ")";
        break;
    case skills::Status::Newer:
        text = "Installed by a newer xo (" + r.installed_version + ")";
        break;
    case skills::Status::ForOtherXo:
        text = "Installed for another xo: " + r.installed_xo_command;
        break;
    case skills::Status::Modified:
        text = "The folder has local changes";
        break;
    case skills::Status::ScopeUnavailable:
        text = r.reason;
        break;
    }
    if (r.xogot_skill_present)
        text += " (the Xogot skill is also here)";
    return to_godot(text);
}

} // namespace

XoSkillDialog::XoSkillDialog() {
    set_title("Install AI Agent Skills");
    set_ok_button_text("Close");
    const float scale = EditorInterface::get_singleton()->get_editor_scale();

    auto *root = memnew(VBoxContainer);
    root->set_custom_minimum_size(Vector2(640, 0) * scale);
    add_child(root);

    auto *intro = memnew(Label);
    intro->set_text("Install the godot-xo skill for a coding agent. The skill tells the agent how to use the "
                    "xo command to control this editor. Project scope writes the skill into this project. "
                    "Global scope writes it into your home folder, for all projects.");
    intro->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    root->add_child(intro);

    auto *scope_row = memnew(HBoxContainer);
    root->add_child(scope_row);
    auto *scope_label = memnew(Label);
    scope_label->set_text("Scope:");
    scope_row->add_child(scope_label);
    scope_ = memnew(OptionButton);
    scope_->add_item("Project", 0);
    scope_->add_item("Global (home folder)", 1);
    scope_->connect("item_selected", callable_mp(this, &XoSkillDialog::on_scope_selected));
    scope_row->add_child(scope_);

    auto *xo_row = memnew(HBoxContainer);
    root->add_child(xo_row);
    xo_label_ = memnew(Label);
    xo_label_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    xo_label_->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    xo_row->add_child(xo_label_);
    auto *choose = memnew(Button);
    choose->set_text("Choose xo...");
    choose->set_tooltip_text("Select the xo executable that the skill tells the agent to run.");
    choose->connect("pressed", callable_mp(this, &XoSkillDialog::on_choose_xo));
    xo_row->add_child(choose);

    grid_ = memnew(GridContainer);
    grid_->set_columns(4);
    root->add_child(grid_);
    for (const auto &agent : skills::agents()) {
        Row row;
        row.agent = &agent;
        auto *name = memnew(Label);
        name->set_text(to_godot(agent.name));
        name->set_custom_minimum_size(Vector2(160, 0) * scale);
        grid_->add_child(name);
        row.status = memnew(Label);
        row.status->set_h_size_flags(Control::SIZE_EXPAND_FILL);
        row.status->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
        row.status->set_custom_minimum_size(Vector2(260, 0) * scale);
        grid_->add_child(row.status);
        const int index = static_cast<int>(rows_.size());
        row.action = memnew(Button);
        row.action->connect("pressed", callable_mp(this, &XoSkillDialog::on_action).bind(index));
        grid_->add_child(row.action);
        row.remove = memnew(Button);
        row.remove->set_text("Remove");
        row.remove->connect("pressed", callable_mp(this, &XoSkillDialog::on_remove).bind(index));
        grid_->add_child(row.remove);
        rows_.push_back(row);
    }

    message_ = memnew(Label);
    message_->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    root->add_child(message_);

    confirm_ = memnew(ConfirmationDialog);
    confirm_->connect("confirmed", callable_mp(this, &XoSkillDialog::on_confirmed));
    add_child(confirm_);

    xo_picker_ = memnew(FileDialog);
    xo_picker_->set_access(FileDialog::ACCESS_FILESYSTEM);
    xo_picker_->set_file_mode(FileDialog::FILE_MODE_OPEN_FILE);
    xo_picker_->set_title("Select the xo Executable");
    xo_picker_->connect("file_selected", callable_mp(this, &XoSkillDialog::on_xo_selected));
    add_child(xo_picker_);
}

skills::Context XoSkillDialog::context() const {
    skills::Context ctx;
    ProjectSettings *ps = ProjectSettings::get_singleton();
    const fs::path addon_dir = u8path(to_std(ps->globalize_path("res://addons/xo")));
    ctx.source_dir = addon_dir / "skills" / skills::kSkillId;
    ctx.project_root = u8path(normalize_path(to_std(ps->globalize_path("res://"))));
    ctx.home = skills::home_dir();
    ctx.version = XO_VERSION;

    // Bundled mode depends on whether this project has a runnable binary for
    // this host. A chosen xo/cli/path acts only as the fallback executable, so
    // it never forces an absolute path into a shared project skill.
    const auto bundled = find_bundled_cli(addon_dir);
    ctx.bundled_cli = bundled.has_value();

    fs::path fallback = configured_xo();
    if (fallback.empty())
        fallback = fallback_xo();
    if (fallback.empty() && bundled)
        fallback = *bundled;
    skills::set_xo(ctx, fallback);
    return ctx;
}

skills::Scope XoSkillDialog::scope() const {
    return scope_->get_selected() == 1 ? skills::Scope::Global : skills::Scope::Project;
}

void XoSkillDialog::open() {
    const fs::path addon_dir =
        u8path(to_std(ProjectSettings::get_singleton()->globalize_path("res://addons/xo")));
    if (auto bundled = find_bundled_cli(addon_dir))
        ensure_executable(*bundled);
    message_->set_text("");
    refresh();
    popup_centered();
}

// The status of one row. A problem becomes ScopeUnavailable with the reason,
// so no exception leaves a Godot signal callback (that stops the editor).
skills::ProbeResult XoSkillDialog::probe_row(int row) {
    skills::ProbeResult r;
    try {
        r = skills::probe(context(), *rows_[row].agent, scope());
    } catch (const std::exception &e) {
        r.status = skills::Status::ScopeUnavailable;
        r.reason = e.what();
    }
    rows_[row].state = r.status;
    return r;
}

void XoSkillDialog::refresh() {
    try {
        const skills::Context ctx = context();
        const skills::Scope current_scope = scope();
        const std::string command = skills::xo_command(ctx, current_scope);
        if (current_scope == skills::Scope::Project && ctx.bundled_cli)
            xo_label_->set_text("xo command: bundled in addons/xo/cli/ (portable across macOS, Linux, and Windows; "
                                "falls back to xo on PATH).");
        else if (current_scope == skills::Scope::Global)
            xo_label_->set_text(to_godot("xo command: bundled in addons/xo/cli/ when present; fallback: " + command));
        else if (ctx.xo_path.empty())
            xo_label_->set_text("xo command: not found. The skill will run \"xo\", so it must be on your PATH. "
                                "Choose the executable, or run `xo addon install` one time.");
        else if (command == "xo")
            xo_label_->set_text(to_godot("xo command: xo (on your PATH: " + path_string(ctx.xo_path) +
                                         "). A project skill uses the name, so the skill is correct for each "
                                         "person who uses the project."));
        else
            xo_label_->set_text(to_godot("xo command: " + command));
    } catch (const std::exception &e) {
        xo_label_->set_text(to_godot(std::string("xo command: ") + e.what()));
    }

    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        Row &row = rows_[i];
        const skills::ProbeResult r = probe_row(i);
        row.status->set_text(status_text(r));
        row.status->set_tooltip_text(to_godot(path_string(r.directory)));
        const char *action = "Install";
        switch (r.status) {
        case skills::Status::Current:
            action = "Reinstall";
            break;
        case skills::Status::Outdated:
        case skills::Status::ForOtherXo:
            action = "Update";
            break;
        case skills::Status::Modified:
        case skills::Status::Newer:
            action = "Replace...";
            break;
        default:
            break;
        }
        row.action->set_text(action);
        row.action->set_disabled(r.status == skills::Status::ScopeUnavailable);
        row.remove->set_text(skills::remove_needs_force(r.status) ? "Remove..." : "Remove");
        row.remove->set_disabled(r.status == skills::Status::NotInstalled ||
                                 r.status == skills::Status::ScopeUnavailable);
    }
}

void XoSkillDialog::on_scope_selected(int) {
    message_->set_text("");
    refresh();
}

void XoSkillDialog::confirm(int row, bool remove, const std::string &title, const std::string &button,
                            const std::string &text) {
    pending_row_ = row;
    pending_remove_ = remove;
    confirm_->set_title(to_godot(title));
    confirm_->set_ok_button_text(to_godot(button));
    confirm_->set_text(to_godot(text));
    confirm_->popup_centered();
}

void XoSkillDialog::on_action(int row) {
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return;
    // Read the disk again: the folder can change while the dialog is open.
    const skills::ProbeResult r = probe_row(row);
    const std::string agent = rows_[row].agent->name;
    if (r.status == skills::Status::Modified) {
        // The wording of Xogot's ConfirmReplaceSheet.
        confirm(row, false, "Replace the Skill?", "Replace",
                "The skill folder for " + agent + " has changes that xo did not make. Replace it with the "
                "shipped skill? Your changes will be lost.\n\n" + path_string(r.directory));
        return;
    }
    if (r.status == skills::Status::Newer) {
        confirm(row, false, "Replace the Skill?", "Replace",
                "A newer xo (" + r.installed_version + ") installed the skill for " + agent +
                    ". Replace it with the skill of xo " XO_VERSION "?");
        return;
    }
    install_row(row);
}

void XoSkillDialog::on_remove(int row) {
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return;
    const skills::ProbeResult r = probe_row(row);
    if (skills::remove_needs_force(r.status)) {
        confirm(row, true, "Remove the Skill?", "Remove",
                "The skill folder for " + std::string(rows_[row].agent->name) +
                    " has changes that xo did not make. Delete the folder? Your changes will be lost.\n\n" +
                    path_string(r.directory));
        return;
    }
    remove_row(row);
}

void XoSkillDialog::on_confirmed() {
    const int row = pending_row_;
    pending_row_ = -1;
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return;
    if (pending_remove_)
        remove_row(row);
    else
        install_row(row);
}

void XoSkillDialog::install_row(int row) {
    const Row &r = rows_[row];
    try {
        const auto result = skills::install(context(), *r.agent, scope());
        message_->set_text(to_godot("Installed the skill for " + std::string(r.agent->name) + " in " +
                                    path_string(result.directory)));
    } catch (const std::exception &e) {
        show_error(e.what());
    }
    refresh();
}

void XoSkillDialog::remove_row(int row) {
    try {
        skills::remove(context(), *rows_[row].agent, scope());
        message_->set_text(to_godot("Removed the skill for " + std::string(rows_[row].agent->name) + "."));
    } catch (const std::exception &e) {
        show_error(e.what());
    }
    refresh();
}

void XoSkillDialog::on_choose_xo() { xo_picker_->popup_centered_ratio(0.6f); }

void XoSkillDialog::on_xo_selected(const String &path) {
    Ref<EditorSettings> settings = EditorInterface::get_singleton()->get_editor_settings();
    if (settings.is_valid())
        settings->set_setting(kXoPathSetting, path);
    refresh();
}

void XoSkillDialog::show_error(const std::string &message) {
    message_->set_text(to_godot("Error: " + message));
    UtilityFunctions::push_error(to_godot("xo: " + message));
}

} // namespace xo
