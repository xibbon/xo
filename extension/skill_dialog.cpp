#include "skill_dialog.hpp"

#include <algorithm>
#include <filesystem>

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_settings.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/h_separator.hpp>
#include <godot_cpp/classes/popup_menu.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "config.hpp"
#include "godot_util.hpp"
#include "paths.hpp"

using namespace godot;
namespace fs = std::filesystem;

namespace xo {

namespace {

constexpr const char *kXoPathSetting = "xo/cli/path";

enum RowMenuId {
    MENU_SWITCH_MCP = 1,
    MENU_SWITCH_CLI = 2,
    MENU_REINSTALL = 3,
    MENU_REGISTER_MCP = 4,
    MENU_REMOVE_MCP = 5,
    MENU_MCP_SETUP = 6,
    MENU_MARK_SET_UP = 7,
    MENU_MARK_NOT_SET_UP = 8,
    MENU_REMOVE = 9,
};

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

Ref<Texture2D> editor_icon(const char *name) {
    Control *base = EditorInterface::get_singleton()->get_base_control();
    if (base && base->has_theme_icon(name, "EditorIcons"))
        return base->get_theme_icon(name, "EditorIcons");
    return Ref<Texture2D>();
}

void apply_icon(TextureRect *rect, const char *icon_name, const Color &modulate) {
    if (!rect)
        return;
    Ref<Texture2D> tex = editor_icon(icon_name);
    if (tex.is_null())
        tex = editor_icon("GuiRadioUnchecked");
    rect->set_texture(tex);
    rect->set_modulate(modulate);
}

std::string interface_badge(skills::Interface iface) {
    return iface == skills::Interface::Mcp ? " [MCP]" : " [CLI]";
}

} // namespace

// ---------------------------------------------------------------------------
// XoMcpSetupDialog

XoMcpSetupDialog::XoMcpSetupDialog() {
    set_title("MCP Setup");
    set_ok_button_text("Done");
    set_flag(Window::FLAG_RESIZE_DISABLED, false);
    set_wrap_controls(false);
    const float scale = EditorInterface::get_singleton()->get_editor_scale();

    auto *root = memnew(VBoxContainer);
    root->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    root->set_v_size_flags(Control::SIZE_EXPAND_FILL);
    root->set_custom_minimum_size(Vector2(500, 320) * scale);
    add_child(root);

    auto *client_row = memnew(HBoxContainer);
    root->add_child(client_row);
    auto *client_lbl = memnew(Label);
    client_lbl->set_text("Client:");
    client_row->add_child(client_lbl);

    client_ = memnew(OptionButton);
    int idx = 0;
    for (const auto &ag : skills::agents())
        client_->add_item(to_godot(ag.name), idx++);
    client_->add_item("Other (.mcp.json)", idx);
    client_->connect("item_selected", callable_mp(this, &XoMcpSetupDialog::on_client_selected));
    client_row->add_child(client_);

    path_label_ = memnew(Label);
    path_label_->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    root->add_child(path_label_);

    cli_box_ = memnew(VBoxContainer);
    root->add_child(cli_box_);
    auto *cli_hdr = memnew(Label);
    cli_hdr->set_text("Run this command in Terminal:");
    cli_box_->add_child(cli_hdr);

    auto *cli_row = memnew(HBoxContainer);
    cli_box_->add_child(cli_row);
    cli_edit_ = memnew(LineEdit);
    cli_edit_->set_editable(false);
    cli_edit_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    cli_row->add_child(cli_edit_);

    copy_cli_ = memnew(Button);
    copy_cli_->set_text("Copy");
    copy_cli_->set_custom_minimum_size(Vector2(72, 0) * scale);
    copy_cli_->connect("pressed", callable_mp(this, &XoMcpSetupDialog::on_copy_cli));
    cli_row->add_child(copy_cli_);

    auto *snip_hdr_row = memnew(HBoxContainer);
    root->add_child(snip_hdr_row);
    snippet_header_ = memnew(Label);
    snippet_header_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    snippet_header_->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    snip_hdr_row->add_child(snippet_header_);

    copy_snippet_ = memnew(Button);
    copy_snippet_->set_text("Copy");
    copy_snippet_->set_custom_minimum_size(Vector2(72, 0) * scale);
    copy_snippet_->connect("pressed", callable_mp(this, &XoMcpSetupDialog::on_copy_snippet));
    snip_hdr_row->add_child(copy_snippet_);

    snippet_edit_ = memnew(TextEdit);
    snippet_edit_->set_editable(false);
    snippet_edit_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    snippet_edit_->set_v_size_flags(Control::SIZE_EXPAND_FILL);
    snippet_edit_->set_custom_minimum_size(Vector2(0, 140) * scale);
    root->add_child(snippet_edit_);

    notes_label_ = memnew(Label);
    notes_label_->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    root->add_child(notes_label_);

    connect("confirmed", callable_mp(this, &XoMcpSetupDialog::on_dialog_closed));
    connect("canceled", callable_mp(this, &XoMcpSetupDialog::on_dialog_closed));
}

void XoMcpSetupDialog::open_for(const skills::Context &ctx, const skills::Agent *agent, skills::Scope scope) {
    ctx_ = ctx;
    scope_ = scope;

    const auto &all = skills::agents();
    int sel = static_cast<int>(all.size()); // "Other (.mcp.json)"
    if (agent) {
        for (int i = 0; i < static_cast<int>(all.size()); ++i) {
            if (std::string(all[i].id) == agent->id) {
                sel = i;
                break;
            }
        }
    }
    client_->select(sel);
    populate_for_selection();

    const float scale = EditorInterface::get_singleton()->get_editor_scale();
    popup_centered_clamped(Vector2i(static_cast<int>(580 * scale), static_cast<int>(420 * scale)), 0.78f);
}

void XoMcpSetupDialog::populate_for_selection() {
    copy_cli_->set_text("Copy");
    copy_snippet_->set_text("Copy");

    const auto &all = skills::agents();
    const int sel = client_->get_selected();
    const skills::Agent *agent = (sel >= 0 && sel < static_cast<int>(all.size())) ? &all[sel] : nullptr;
    const auto g = mcp_config::setup_guidance(ctx_, agent, scope_);

    if (!g.unavailable_reason.empty()) {
        path_label_->set_text(to_godot(g.unavailable_reason));
        cli_box_->set_visible(false);
        cli_edit_->set_text("");
        snippet_header_->set_visible(false);
        copy_snippet_->set_visible(false);
        snippet_edit_->set_visible(false);
        snippet_edit_->set_text("");
        notes_label_->set_text("");
        return;
    }

    snippet_header_->set_visible(true);
    copy_snippet_->set_visible(true);
    snippet_edit_->set_visible(true);
    path_label_->set_text(to_godot("Config file: " + g.display_path));
    if (!g.cli_command.empty()) {
        cli_box_->set_visible(true);
        cli_edit_->set_text(to_godot(g.cli_command));
        snippet_header_->set_text(to_godot("Or add this entry to " + g.display_path + ":"));
    } else {
        cli_box_->set_visible(false);
        cli_edit_->set_text("");
        snippet_header_->set_text(to_godot("Add this entry to " + g.display_path + ":"));
    }
    snippet_edit_->set_text(to_godot(g.snippet));

    std::string notes;
    if (g.project_trust_note)
        notes += "Some clients prompt you to trust a project MCP server on first open.\n";
    if (g.platform_specific_path_note)
        notes += "The bundled path is specific to this OS/architecture. Install xo on PATH for a cross-platform \"xo\" entry.\n";
    if (g.local_path_note)
        notes += "This entry uses a machine-local absolute path; avoid committing it to a shared repository.\n";
    notes += "Automatic MCP registration targets agents running on the same OS as the Godot editor.";
    notes_label_->set_text(to_godot(notes));
}

void XoMcpSetupDialog::on_client_selected(int) { populate_for_selection(); }

void XoMcpSetupDialog::acknowledge_if_unprobeable() {
    const auto &all = skills::agents();
    const int sel = client_->get_selected();
    if (sel >= 0 && sel < static_cast<int>(all.size())) {
        const skills::Agent &ag = all[sel];
        if (ag.mcp_mode == skills::McpMode::ManualUnprobeable) {
            remember_manual_mcp_managed(mcp_config::manual_managed_key(ctx_, ag, scope_), true);
        }
    }
}

void XoMcpSetupDialog::on_copy_cli() {
    if (DisplayServer *ds = DisplayServer::get_singleton())
        ds->clipboard_set(cli_edit_->get_text());
    copy_cli_->set_text("Copied");
    copy_snippet_->set_text("Copy");
    acknowledge_if_unprobeable();
}

void XoMcpSetupDialog::on_copy_snippet() {
    if (DisplayServer *ds = DisplayServer::get_singleton())
        ds->clipboard_set(snippet_edit_->get_text());
    copy_snippet_->set_text("Copied");
    copy_cli_->set_text("Copy");
    acknowledge_if_unprobeable();
}

void XoMcpSetupDialog::on_dialog_closed() {
    if (on_closed_)
        on_closed_();
}

// ---------------------------------------------------------------------------
// XoSkillDialog

XoSkillDialog::XoSkillDialog() {
    set_title("Install AI Agent Skills");
    set_ok_button_text("Close");
    set_flag(Window::FLAG_RESIZE_DISABLED, false);
    set_wrap_controls(false);
    const float scale = EditorInterface::get_singleton()->get_editor_scale();

    auto *root = memnew(VBoxContainer);
    root->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    root->set_v_size_flags(Control::SIZE_EXPAND_FILL);
    root->set_custom_minimum_size(Vector2(580, 0) * scale);
    add_child(root);

    auto *intro = memnew(Label);
    intro->set_text("Let coding agents build games in Godot. Install the godot-xo skill for each agent you use.");
    intro->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    root->add_child(intro);

    auto *controls_row = memnew(HBoxContainer);
    root->add_child(controls_row);

    auto *scope_label = memnew(Label);
    scope_label->set_text("Scope:");
    controls_row->add_child(scope_label);
    scope_ = memnew(OptionButton);
    scope_->add_item("Project", 0);
    scope_->add_item("Global (home folder)", 1);
    scope_->connect("item_selected", callable_mp(this, &XoSkillDialog::on_scope_selected));
    controls_row->add_child(scope_);

    auto *spacer = memnew(Control);
    spacer->set_custom_minimum_size(Vector2(14, 0) * scale);
    controls_row->add_child(spacer);

    auto *iface_label = memnew(Label);
    iface_label->set_text("Interface for new installs:");
    controls_row->add_child(iface_label);
    interface_ = memnew(OptionButton);
    interface_->add_item("MCP", 0);
    interface_->add_item("CLI", 1);
    const auto saved_iface = stored_default_skill_interface();
    interface_->select((saved_iface && *saved_iface == "cli") ? 1 : 0);
    interface_->set_tooltip_text("Controls newly installed skills only. Already-installed skills keep their interface "
                                 "until you explicitly switch them from the row menu.");
    interface_->connect("item_selected", callable_mp(this, &XoSkillDialog::on_interface_selected));
    controls_row->add_child(interface_);

    help_toggle_ = memnew(Button);
    help_toggle_->set_flat(true);
    help_toggle_->set_text("Choosing between MCP and CLI");
    help_toggle_->set_h_size_flags(Control::SIZE_SHRINK_BEGIN);
    help_toggle_->set_button_icon(editor_icon("GuiTreeArrowRight"));
    help_toggle_->connect("pressed", callable_mp(this, &XoSkillDialog::on_toggle_help));
    root->add_child(help_toggle_);

    help_text_ = memnew(Label);
    help_text_->set_visible(false);
    help_text_->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    help_text_->set_text(
        "MCP (Recommended): The agent calls Godot tools directly via `xo mcp` and can run multi-step scripts in one "
        "call. xo adds a \"godot-xo\" server entry to supported agents' config files on this OS.\n"
        "CLI: The agent runs `xo` shell commands and does not modify MCP config files. Use this for shell-only "
        "workflows or if you do not want to register an MCP server.");
    root->add_child(help_text_);

    auto *xo_row = memnew(HBoxContainer);
    root->add_child(xo_row);
    xo_label_ = memnew(Label);
    xo_label_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    xo_label_->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    xo_row->add_child(xo_label_);
    auto *choose = memnew(Button);
    choose->set_text("Choose xo...");
    choose->set_tooltip_text("Select the xo executable that the skill and MCP server entry run.");
    choose->connect("pressed", callable_mp(this, &XoSkillDialog::on_choose_xo));
    xo_row->add_child(choose);

    scroll_ = memnew(ScrollContainer);
    scroll_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    scroll_->set_v_size_flags(Control::SIZE_EXPAND_FILL);
    scroll_->set_horizontal_scroll_mode(ScrollContainer::SCROLL_MODE_DISABLED);
    scroll_->set_vertical_scroll_mode(ScrollContainer::SCROLL_MODE_AUTO);
    scroll_->set_follow_focus(true);
    scroll_->set_custom_minimum_size(Vector2(0, 200) * scale);
    root->add_child(scroll_);

    grid_ = memnew(GridContainer);
    grid_->set_columns(5);
    grid_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    scroll_->add_child(grid_);
    for (const auto &agent : skills::agents()) {
        Row row;
        row.agent = &agent;

        row.icon = memnew(TextureRect);
        row.icon->set_stretch_mode(TextureRect::STRETCH_KEEP_ASPECT_CENTERED);
        row.icon->set_custom_minimum_size(Vector2(18, 18) * scale);
        grid_->add_child(row.icon);

        row.name_badge = memnew(Label);
        row.name_badge->set_text(to_godot(agent.name));
        row.name_badge->set_custom_minimum_size(Vector2(165, 0) * scale);
        grid_->add_child(row.name_badge);

        row.status = memnew(Label);
        row.status->set_h_size_flags(Control::SIZE_EXPAND_FILL);
        row.status->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
        row.status->set_custom_minimum_size(Vector2(220, 0) * scale);
        grid_->add_child(row.status);

        const int index = static_cast<int>(rows_.size());
        row.action = memnew(Button);
        row.action->set_custom_minimum_size(Vector2(108, 0) * scale);
        row.action->connect("pressed", callable_mp(this, &XoSkillDialog::on_primary_action).bind(index));
        grid_->add_child(row.action);

        row.menu = memnew(MenuButton);
        row.menu->set_text("...");
        row.menu->set_flat(false);
        row.menu->set_custom_minimum_size(Vector2(34, 0) * scale);
        row.menu->set_tooltip_text(to_godot(std::string("More actions for ") + agent.name));
        if (PopupMenu *popup = row.menu->get_popup()) {
            popup->connect("id_pressed", callable_mp(this, &XoSkillDialog::on_menu_item).bind(index));
        }
        grid_->add_child(row.menu);

        rows_.push_back(row);
    }

    root->add_child(memnew(HSeparator));

    auto *other_row = memnew(HBoxContainer);
    root->add_child(other_row);
    auto *other_lbl = memnew(Label);
    other_lbl->set_text("Other MCP clients — Connect any client that can start an MCP server.");
    other_lbl->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    other_lbl->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    other_row->add_child(other_lbl);
    auto *other_btn = memnew(Button);
    other_btn->set_text("MCP Setup...");
    other_btn->connect("pressed", callable_mp(this, &XoSkillDialog::on_other_mcp_setup));
    other_row->add_child(other_btn);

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

    mcp_setup_ = memnew(XoMcpSetupDialog);
    mcp_setup_->set_on_closed([this]() { refresh(); });
    add_child(mcp_setup_);
}

skills::Context XoSkillDialog::context(std::optional<skills::Interface> desired) const {
    skills::Context ctx;
    ProjectSettings *ps = ProjectSettings::get_singleton();
    const fs::path addon_dir = u8path(to_std(ps->globalize_path("res://addons/xo")));
    ctx.source_dir = addon_dir / "skills" / skills::kSkillId;
    ctx.project_root = u8path(normalize_path(to_std(ps->globalize_path("res://"))));
    ctx.home = skills::home_dir();
    skills::populate_env_overrides(ctx);
    // When Godot launches from Finder/Dock, shell exports (CLAUDE_CONFIG_DIR,
    // CODEX_HOME, XDG_CONFIG_HOME, etc.) are absent from the process env.
    // Fall back to overrides captured when the CLI last ran in the user's shell.
    const auto saved_env = stored_env_overrides();
    auto fill = [&](std::optional<fs::path> &field, const char *key) {
        if (!field) {
            auto it = saved_env.find(key);
            if (it != saved_env.end())
                field = it->second;
        }
    };
    fill(ctx.xdg_config_home, "XDG_CONFIG_HOME");
    fill(ctx.claude_config_dir, "CLAUDE_CONFIG_DIR");
    fill(ctx.codex_home, "CODEX_HOME");
    fill(ctx.opencode_config, "OPENCODE_CONFIG");
    fill(ctx.opencode_config_dir, "OPENCODE_CONFIG_DIR");
    fill(ctx.hermes_home, "HERMES_HOME");
    fill(ctx.copilot_home, "COPILOT_HOME");
    fill(ctx.pi_agent_dir, "PI_CODING_AGENT_DIR");
    ctx.version = XO_VERSION;
    ctx.desired_interface = desired;

    // Bundled mode depends on whether this project has a runnable binary for
    // this host. A chosen xo/cli/path acts only as the fallback executable, so
    // it never forces an absolute path into a shared project skill.
    const auto bundled = find_bundled_cli(addon_dir);
    ctx.bundled_cli = bundled.has_value();

    const fs::path explicit_xo = configured_xo();
    fs::path fallback = explicit_xo;
    if (fallback.empty())
        fallback = fallback_xo();
    if (fallback.empty() && bundled)
        fallback = *bundled;
    skills::set_xo(ctx, fallback);

    // Finder/Dock Godot launches often have a minimal PATH; agree with the CLI
    // when config.json recorded that `xo` is on the user's shell PATH (unless
    // the user explicitly chose a different executable via xo/cli/path).
    if (!ctx.xo_on_path && stored_cli_on_path()) {
        if (explicit_xo.empty()) {
            ctx.xo_on_path = true;
        } else if (auto stored = stored_cli_path()) {
            if (same_executable(*stored, explicit_xo))
                ctx.xo_on_path = true;
        }
    }
    return ctx;
}

skills::Scope XoSkillDialog::scope() const {
    return scope_->get_selected() == 1 ? skills::Scope::Global : skills::Scope::Project;
}

skills::Interface XoSkillDialog::new_install_interface() const {
    return interface_ && interface_->get_selected() == 1 ? skills::Interface::Cli : skills::Interface::Mcp;
}

void XoSkillDialog::size_and_popup() {
    const float scale = EditorInterface::get_singleton()->get_editor_scale();
    Vector2i target(static_cast<int>(760 * scale), static_cast<int>(600 * scale));
    Vector2i max_size(0, 0);

    // Clamp the dialog well inside the current screen's usable rect (which
    // excludes the Windows taskbar / macOS Dock and menu bar) and the parent
    // editor window so the titlebar and bottom "Close" button stay visible even
    // when Godot runs fullscreen or at high DPI.
    if (DisplayServer *ds = DisplayServer::get_singleton()) {
        const int32_t screen = ds->window_get_current_screen(DisplayServer::MAIN_WINDOW_ID);
        const Rect2i usable = ds->screen_get_usable_rect(screen);
        if (usable.size.x > 0 && usable.size.y > 0) {
            max_size = Vector2i(std::max(320, static_cast<int>(usable.size.x * 0.85f)),
                                std::max(280, static_cast<int>(usable.size.y * 0.80f)));
        }
    }
    if (Control *base = EditorInterface::get_singleton()->get_base_control()) {
        if (Window *parent_win = base->get_window()) {
            const Vector2i psize = parent_win->get_size();
            if (psize.x > 0 && psize.y > 0) {
                const Vector2i parent_max(std::max(320, static_cast<int>(psize.x * 0.90f)),
                                          std::max(280, static_cast<int>(psize.y * 0.84f)));
                if (max_size.x == 0 || max_size.y == 0) {
                    max_size = parent_max;
                } else {
                    max_size.x = std::min(max_size.x, parent_max.x);
                    max_size.y = std::min(max_size.y, parent_max.y);
                }
            }
        }
    }

    if (max_size.x > 0 && max_size.y > 0) {
        target.x = std::min(target.x, max_size.x);
        target.y = std::min(target.y, max_size.y);
        const Vector2i min_sz(std::min(static_cast<int>(560 * scale), max_size.x),
                              std::min(static_cast<int>(340 * scale), max_size.y));
        set_min_size(min_sz);
        set_max_size(max_size);
    }
    popup_centered_clamped(target, 0.80f);
}

void XoSkillDialog::open() {
    const fs::path addon_dir =
        u8path(to_std(ProjectSettings::get_singleton()->globalize_path("res://addons/xo")));
    if (auto bundled = find_bundled_cli(addon_dir))
        ensure_executable(*bundled);
    if (auto saved_iface = stored_default_skill_interface())
        interface_->select(*saved_iface == "cli" ? 1 : 0);
    message_->set_text("");
    refresh();
    size_and_popup();
}

void XoSkillDialog::probe_row(int row, const skills::Context &ctx, skills::Scope current_scope) {
    Row &r = rows_[row];
    try {
        r.skill_state = skills::probe(ctx, *r.agent, current_scope);
    } catch (const std::exception &e) {
        r.skill_state = skills::ProbeResult{};
        r.skill_state.status = skills::Status::ScopeUnavailable;
        r.skill_state.reason = e.what();
    }
    try {
        r.mcp_state = mcp_config::probe(ctx, *r.agent, current_scope);
    } catch (const std::exception &e) {
        r.mcp_state = mcp_config::ProbeResult{};
        r.mcp_state.status = mcp_config::Status::ProbeError;
        r.mcp_state.error = e.what();
    }
}

void XoSkillDialog::populate_row_menu(int index) {
    Row &row = rows_[index];
    PopupMenu *popup = row.menu->get_popup();
    if (!popup)
        return;
    popup->clear();

    const bool installed = row.skill_state.status != skills::Status::NotInstalled &&
                           row.skill_state.status != skills::Status::ScopeUnavailable;
    row.menu->set_visible(installed);
    if (!installed)
        return;

    const bool known_iface = skills::has_known_interface(row.skill_state);
    const bool is_mcp = known_iface && (row.skill_state.installed_interface == skills::Interface::Mcp);
    const bool is_cli = known_iface && (row.skill_state.installed_interface == skills::Interface::Cli);
    const bool is_auto = (row.agent->mcp_mode == skills::McpMode::Automatic);
    const auto ms = row.mcp_state.status;

    if (!is_mcp && row.agent->mcp_mode != skills::McpMode::Unsupported)
        popup->add_item("Switch to MCP (Recommended)", MENU_SWITCH_MCP);
    if (!is_cli)
        popup->add_item("Switch to CLI", MENU_SWITCH_CLI);
    popup->add_item("Reinstall Skill", MENU_REINSTALL);
    if (is_mcp && is_auto && ms == mcp_config::Status::NotRegistered)
        popup->add_item("Register MCP Server", MENU_REGISTER_MCP);
    if (is_auto && (ms == mcp_config::Status::RegisteredCurrent || ms == mcp_config::Status::RegisteredForOtherXo))
        popup->add_item("Remove MCP Server", MENU_REMOVE_MCP);
    if (is_mcp)
        popup->add_item("MCP Setup...", MENU_MCP_SETUP);
    if (is_mcp && row.agent->mcp_mode == skills::McpMode::ManualUnprobeable) {
        const std::string key = mcp_config::manual_managed_key(context(), *row.agent, scope());
        if (stored_manual_mcp_managed(key))
            popup->add_item("Mark Server as Not Set Up", MENU_MARK_NOT_SET_UP);
        else
            popup->add_item("Mark Server as Set Up", MENU_MARK_SET_UP);
    }
    popup->add_separator();
    popup->add_item(skills::remove_needs_force(row.skill_state.status) ? "Remove..." : "Remove", MENU_REMOVE);
}

void XoSkillDialog::refresh() {
    const skills::Context ctx = context();
    const skills::Scope current_scope = scope();
    const skills::Interface new_iface = new_install_interface();

    try {
        const std::string command = skills::xo_command(ctx, current_scope);
        const std::string mcp_cmd = mcp_config::target_command(ctx, current_scope);
        if (current_scope == skills::Scope::Project && ctx.bundled_cli && !ctx.xo_on_path)
            xo_label_->set_text(to_godot("xo command: bundled in addons/xo/cli/ (MCP server entry: " + mcp_cmd + ")"));
        else if (ctx.xo_on_path)
            xo_label_->set_text(to_godot("xo command: xo (on PATH: " + path_string(ctx.xo_path) + ")"));
        else if (ctx.xo_path.empty())
            xo_label_->set_text("xo command: not found. Choose the executable or install xo on PATH.");
        else
            xo_label_->set_text(to_godot("xo command: " + command));
    } catch (const std::exception &e) {
        xo_label_->set_text(to_godot(std::string("xo command: ") + e.what()));
    }

    const Color kNeutral(0.70f, 0.70f, 0.70f, 1.0f);
    const Color kGreen(0.45f, 0.85f, 0.45f, 1.0f);
    const Color kBlue(0.45f, 0.72f, 1.0f, 1.0f);
    const Color kOrange(1.0f, 0.75f, 0.30f, 1.0f);
    const Color kRed(1.0f, 0.45f, 0.45f, 1.0f);

    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        Row &row = rows_[i];
        probe_row(i, ctx, current_scope);

        const auto &sr = row.skill_state;
        const auto &mr = row.mcp_state;
        const bool installed = sr.status != skills::Status::NotInstalled && sr.status != skills::Status::ScopeUnavailable;

        std::string title = row.agent->name;
        if (installed) {
            if (skills::has_known_interface(sr))
                title += interface_badge(sr.installed_interface);
            else
                title += " [Unknown]";
        }
        row.name_badge->set_text(to_godot(title));

        std::string text;
        const char *icon_name = "GuiRadioUnchecked";
        Color icon_color = kNeutral;
        row.primary = PrimaryAction::None;
        const char *btn_label = "";

        const std::string file_disp = mr.display_path.empty() ? ".mcp.json" : mr.display_path;
        const bool cline_managed = (row.agent->mcp_mode == skills::McpMode::ManualUnprobeable) &&
                                   stored_manual_mcp_managed(mcp_config::manual_managed_key(ctx, *row.agent, current_scope));

        // 15-state precedence table (matches docs/xo-skill-upgrade-plan.md & upstream §2.2).
        if (sr.status == skills::Status::ScopeUnavailable) {
            // Priority 1
            icon_name = "StatusError";
            icon_color = kRed;
            text = sr.reason;
        } else if (sr.status == skills::Status::NotInstalled) {
            // Priorities 2, 3, 4
            icon_name = "GuiRadioUnchecked";
            icon_color = kNeutral;
            row.primary = PrimaryAction::Install;
            btn_label = "Install";
            if (new_iface == skills::Interface::Mcp) {
                if (row.agent->mcp_mode == skills::McpMode::Automatic)
                    text = "Adds a skill and edits " + file_disp;
                else
                    text = "Adds a skill. You add the MCP server.";
            } else {
                text = "Adds a skill";
            }
        } else if (sr.status == skills::Status::Modified || sr.status == skills::Status::Newer) {
            // Priority 5
            icon_name = "StatusWarning";
            icon_color = kOrange;
            row.primary = PrimaryAction::Replace;
            btn_label = "Replace...";
            text = (sr.status == skills::Status::Modified)
                       ? "You changed this skill after you installed it"
                       : ("Installed by a newer xo (" + sr.installed_version + ")");
        } else if (sr.status == skills::Status::Outdated || sr.status == skills::Status::ForOtherXo) {
            // Priority 6
            icon_name = "Reload";
            icon_color = kBlue;
            row.primary = PrimaryAction::Update;
            btn_label = "Update";
            text = (sr.status == skills::Status::Outdated)
                       ? ("Skill version " XO_VERSION " is available")
                       : ("Installed for another xo: " + sr.installed_xo_command);
        } else if (sr.installed_interface == skills::Interface::Cli) {
            // Priority 7
            icon_name = "StatusSuccess";
            icon_color = kGreen;
            text = "Skill installed";
        } else if (mr.status == mcp_config::Status::ParseError || mr.status == mcp_config::Status::ProbeError) {
            // Priority 8
            icon_name = "StatusWarning";
            icon_color = kOrange;
            row.primary = PrimaryAction::McpSetup;
            btn_label = "MCP Setup...";
            text = "Cannot read " + file_disp + ". Correct its syntax or add the server yourself.";
        } else if (mr.status == mcp_config::Status::RegisteredCustomForOtherXo ||
                   mr.status == mcp_config::Status::ManualRegisteredForOtherXo) {
            // Priority 9
            icon_name = "StatusWarning";
            icon_color = kOrange;
            row.primary = PrimaryAction::McpSetup;
            btn_label = "MCP Setup...";
            text = "Custom server entry uses xo at " + mr.command + ". Update it manually.";
        } else if (mr.status == mcp_config::Status::RegisteredForOtherXo) {
            // Priority 10
            icon_name = "Reload";
            icon_color = kBlue;
            row.primary = PrimaryAction::Update;
            btn_label = "Update";
            text = "xo moved. Update its path in " + file_disp;
        } else if (mr.status == mcp_config::Status::NotRegistered) {
            // Priority 11
            icon_name = "Reload";
            icon_color = kBlue;
            row.primary = PrimaryAction::RegisterMcp;
            btn_label = "Register MCP";
            text = "The server is not in " + file_disp;
        } else if (mr.status == mcp_config::Status::ManualSetup && !cline_managed) {
            // Priority 12
            icon_name = "Reload";
            icon_color = kBlue;
            row.primary = PrimaryAction::McpSetup;
            btn_label = "MCP Setup...";
            text = "Add the server to " + file_disp;
        } else if (mr.status == mcp_config::Status::RegisteredCurrent ||
                   mr.status == mcp_config::Status::ManualRegisteredCurrent) {
            // Priority 13
            icon_name = "StatusSuccess";
            icon_color = kGreen;
            text = "Skill installed. Server registered in " + file_disp;
        } else if (mr.status == mcp_config::Status::RegisteredCustomCurrent) {
            // Priority 14
            icon_name = "StatusSuccess";
            icon_color = kGreen;
            text = "Skill installed. Your custom server entry is kept.";
        } else {
            // Priority 15 (Cline marked set up)
            icon_name = "StatusSuccess";
            icon_color = kGreen;
            text = "Skill installed. You manage the server.";
        }

        if (sr.xogot_skill_present)
            text += " (Xogot skill is also here)";

        apply_icon(row.icon, icon_name, icon_color);
        row.status->set_text(to_godot(text));
        row.status->set_tooltip_text(to_godot(path_string(sr.directory)));

        row.action->set_visible(row.primary != PrimaryAction::None);
        row.action->set_text(btn_label);
        row.action->set_disabled(row.primary == PrimaryAction::None);

        populate_row_menu(i);
    }
}

void XoSkillDialog::on_scope_selected(int) {
    message_->set_text("");
    refresh();
}

void XoSkillDialog::on_interface_selected(int) {
    remember_default_skill_interface(new_install_interface() == skills::Interface::Mcp ? "mcp" : "cli");
    message_->set_text("");
    refresh();
}

void XoSkillDialog::on_toggle_help() {
    help_expanded_ = !help_expanded_;
    help_text_->set_visible(help_expanded_);
    help_toggle_->set_button_icon(editor_icon(help_expanded_ ? "GuiTreeArrowDown" : "GuiTreeArrowRight"));
}

void XoSkillDialog::confirm(int row, PendingOp op, std::optional<skills::Interface> target_iface,
                            const std::string &title, const std::string &button, const std::string &text) {
    pending_row_ = row;
    pending_op_ = op;
    pending_iface_ = target_iface;
    confirm_->set_title(to_godot(title));
    confirm_->set_ok_button_text(to_godot(button));
    confirm_->set_text(to_godot(text));
    confirm_->popup_centered_clamped();
}

XoSkillDialog::PrimaryAction XoSkillDialog::compute_primary_action(const Row &row, const skills::Context &ctx,
                                                                   skills::Scope current_scope,
                                                                   skills::Interface new_iface) const {
    (void)new_iface;
    const auto &sr = row.skill_state;
    const auto &mr = row.mcp_state;
    const bool cline_managed = (row.agent->mcp_mode == skills::McpMode::ManualUnprobeable) &&
                               stored_manual_mcp_managed(mcp_config::manual_managed_key(ctx, *row.agent, current_scope));
    if (sr.status == skills::Status::ScopeUnavailable)
        return PrimaryAction::None;
    if (sr.status == skills::Status::NotInstalled)
        return PrimaryAction::Install;
    if (sr.status == skills::Status::Modified || sr.status == skills::Status::Newer)
        return PrimaryAction::Replace;
    if (sr.status == skills::Status::Outdated || sr.status == skills::Status::ForOtherXo)
        return PrimaryAction::Update;
    if (sr.installed_interface == skills::Interface::Cli)
        return PrimaryAction::None;
    if (mr.status == mcp_config::Status::ParseError || mr.status == mcp_config::Status::ProbeError ||
        mr.status == mcp_config::Status::RegisteredCustomForOtherXo ||
        mr.status == mcp_config::Status::ManualRegisteredForOtherXo)
        return PrimaryAction::McpSetup;
    if (mr.status == mcp_config::Status::RegisteredForOtherXo)
        return PrimaryAction::Update;
    if (mr.status == mcp_config::Status::NotRegistered)
        return PrimaryAction::RegisterMcp;
    if (mr.status == mcp_config::Status::ManualSetup && !cline_managed)
        return PrimaryAction::McpSetup;
    return PrimaryAction::None;
}

void XoSkillDialog::on_primary_action(int row) {
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return;
    const skills::Context ctx = context();
    const skills::Scope sc = scope();
    probe_row(row, ctx, sc);
    Row &r = rows_[row];
    const std::string agent_name = r.agent->name;
    // Recompute the action from the freshly probed disk state so edits made
    // after the last refresh() can never bypass confirmation.
    const PrimaryAction fresh = compute_primary_action(r, ctx, sc, new_install_interface());
    r.primary = fresh;

    if (skills::install_needs_force(r.skill_state.status)) {
        const skills::Interface replace_iface =
            (r.skill_state.has_manifest || r.skill_state.status == skills::Status::Current)
                ? r.skill_state.installed_interface
                : new_install_interface();
        if (r.skill_state.status == skills::Status::Modified) {
            confirm(row, PendingOp::Install, replace_iface, "Replace the Skill?", "Replace",
                    "The skill folder for " + agent_name +
                        " has changes that xo did not make. Replace it with the shipped skill? Your changes will be "
                        "lost.\n\n" +
                        path_string(r.skill_state.directory));
        } else {
            confirm(row, PendingOp::Install, replace_iface, "Replace the Skill?", "Replace",
                    "A newer xo (" + r.skill_state.installed_version + ") installed the skill for " + agent_name +
                        ". Replace it with the skill of xo " XO_VERSION "?");
        }
        return;
    }

    switch (fresh) {
    case PrimaryAction::None:
        refresh();
        return;
    case PrimaryAction::Install:
        perform_install(row, new_install_interface());
        return;
    case PrimaryAction::Replace:
        // Handled above by install_needs_force().
        refresh();
        return;
    case PrimaryAction::Update:
        if (r.skill_state.status == skills::Status::Current &&
            r.mcp_state.status == mcp_config::Status::RegisteredForOtherXo) {
            perform_register_mcp(row);
        } else {
            // Combined update rule (Priority 6): preserve installed interface and
            // update managed/absent MCP config alongside the skill.
            perform_install(row, std::nullopt);
        }
        return;
    case PrimaryAction::RegisterMcp:
        perform_register_mcp(row);
        return;
    case PrimaryAction::McpSetup:
        mcp_setup_->open_for(ctx, r.agent, sc);
        return;
    }
}

void XoSkillDialog::on_menu_item(int id, int row) {
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return;
    const skills::Context ctx = context();
    const skills::Scope sc = scope();
    probe_row(row, ctx, sc);
    const Row &r = rows_[row];
    const std::string agent_name = r.agent->name;

    switch (id) {
    case MENU_SWITCH_MCP:
        if (skills::install_needs_force(r.skill_state.status)) {
            confirm(row, PendingOp::Install, skills::Interface::Mcp, "Switch to MCP?", "Replace & Switch",
                    "The skill folder for " + agent_name +
                        " has local changes or is from a newer xo. Replace it and switch to MCP?");
        } else {
            perform_install(row, skills::Interface::Mcp);
        }
        return;
    case MENU_SWITCH_CLI:
        if (skills::install_needs_force(r.skill_state.status)) {
            confirm(row, PendingOp::Install, skills::Interface::Cli, "Switch to CLI?", "Replace & Switch",
                    "The skill folder for " + agent_name +
                        " has local changes or is from a newer xo. Replace it and switch to CLI?");
        } else {
            perform_install(row, skills::Interface::Cli);
        }
        return;
    case MENU_REINSTALL: {
        const skills::Interface reinstall_iface =
            (r.skill_state.has_manifest || r.skill_state.status == skills::Status::Current)
                ? r.skill_state.installed_interface
                : new_install_interface();
        if (skills::install_needs_force(r.skill_state.status)) {
            confirm(row, PendingOp::Reinstall, reinstall_iface, "Reinstall the Skill?", "Replace",
                    "The skill folder for " + agent_name +
                        " has changes that xo did not make or is from a newer xo. Replace it?");
        } else {
            perform_install(row, reinstall_iface);
        }
        return;
    }
    case MENU_REGISTER_MCP:
        perform_register_mcp(row);
        return;
    case MENU_REMOVE_MCP:
        perform_remove_mcp(row);
        return;
    case MENU_MCP_SETUP:
        mcp_setup_->open_for(ctx, r.agent, sc);
        return;
    case MENU_MARK_SET_UP:
        remember_manual_mcp_managed(mcp_config::manual_managed_key(ctx, *r.agent, sc), true);
        message_->set_text(to_godot("Marked " + agent_name + " MCP server as set up."));
        refresh();
        return;
    case MENU_MARK_NOT_SET_UP:
        remember_manual_mcp_managed(mcp_config::manual_managed_key(ctx, *r.agent, sc), false);
        message_->set_text(to_godot("Marked " + agent_name + " MCP server as not set up."));
        refresh();
        return;
    case MENU_REMOVE:
        if (skills::remove_needs_force(r.skill_state.status)) {
            confirm(row, PendingOp::Remove, std::nullopt, "Remove the Skill?", "Remove",
                    "The skill folder for " + agent_name +
                        " has changes that xo did not make. Delete the folder? Your changes will be lost.\n\n" +
                        path_string(r.skill_state.directory));
        } else {
            perform_remove(row);
        }
        return;
    default:
        return;
    }
}

void XoSkillDialog::on_other_mcp_setup() { mcp_setup_->open_for(context(), nullptr, scope()); }

void XoSkillDialog::on_confirmed() {
    const int row = pending_row_;
    const PendingOp op = pending_op_;
    const auto iface = pending_iface_;
    pending_row_ = -1;
    pending_op_ = PendingOp::None;
    pending_iface_.reset();
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return;

    if (op == PendingOp::Remove)
        perform_remove(row);
    else if (op == PendingOp::Install || op == PendingOp::Reinstall)
        perform_install(row, iface);
}

void XoSkillDialog::perform_install(int row, std::optional<skills::Interface> explicit_iface) {
    const Row &r = rows_[row];
    const skills::Scope sc = scope();
    const bool was_installed_mcp = skills::is_known_mcp_install(r.skill_state);
    try {
        const skills::Context ctx = context(explicit_iface);
        const auto result = skills::install(ctx, *r.agent, sc);
        std::string msg = "Installed the " +
                          std::string(result.installed_interface == skills::Interface::Mcp ? "MCP" : "CLI") +
                          " skill for " + r.agent->name + ".";

        if (r.agent->mcp_mode == skills::McpMode::Automatic) {
            if (result.installed_interface == skills::Interface::Mcp) {
                const auto m = mcp_config::register_server(ctx, *r.agent, sc);
                if (m.status == mcp_config::Status::RegisteredCurrent)
                    msg += " Server registered in " + m.display_path + ".";
                else if (m.status == mcp_config::Status::RegisteredCustomCurrent ||
                         m.status == mcp_config::Status::RegisteredCustomForOtherXo)
                    msg += " Existing custom server entry in " + m.display_path + " was kept.";
                else if (m.status == mcp_config::Status::ParseError)
                    msg += " Could not edit " + m.display_path + " (" + m.error + ").";
            } else if (was_installed_mcp) {
                // Explicit MCP -> CLI switch on a known xo MCP install: remove managed entry unless shared.
                if (mcp_config::shares_config_with_other_installed_mcp(ctx, *r.agent, sc)) {
                    msg += " Kept shared MCP server entry for another installed MCP agent.";
                } else {
                    const auto m = mcp_config::unregister_server(ctx, *r.agent, sc);
                    if (m.status == mcp_config::Status::NotRegistered)
                        msg += " Removed managed MCP server entry from " + m.display_path + ".";
                }
            }
        } else if (was_installed_mcp && result.installed_interface == skills::Interface::Cli &&
                   r.agent->mcp_mode == skills::McpMode::ManualUnprobeable) {
            const skills::Scope other_sc = (sc == skills::Scope::Project) ? skills::Scope::Global : skills::Scope::Project;
            if (!skills::is_known_mcp_install(skills::probe(ctx, *r.agent, other_sc)))
                remember_manual_mcp_managed(mcp_config::manual_managed_key(ctx, *r.agent, sc), false);
        }
        message_->set_text(to_godot(msg));
    } catch (const std::exception &e) {
        show_error(e.what());
    }
    refresh();
}

void XoSkillDialog::perform_register_mcp(int row) {
    const Row &r = rows_[row];
    const skills::Scope sc = scope();
    try {
        const auto m = mcp_config::register_server(context(), *r.agent, sc);
        if (m.status == mcp_config::Status::RegisteredCurrent)
            message_->set_text(to_godot("Registered godot-xo MCP server in " + m.display_path + "."));
        else if (m.status == mcp_config::Status::ParseError)
            show_error("Cannot edit " + m.display_path + ": " + m.error);
        else
            message_->set_text(to_godot("Kept existing entry in " + m.display_path + "."));
    } catch (const std::exception &e) {
        show_error(e.what());
    }
    refresh();
}

void XoSkillDialog::perform_remove_mcp(int row) {
    const Row &r = rows_[row];
    const skills::Scope sc = scope();
    try {
        const auto m = mcp_config::unregister_server(context(), *r.agent, sc);
        if (m.status == mcp_config::Status::NotRegistered)
            message_->set_text(to_godot("Removed godot-xo MCP server from " + m.display_path + "."));
        else
            message_->set_text(to_godot("Left custom or unreadable entry in " + m.display_path + " untouched."));
    } catch (const std::exception &e) {
        show_error(e.what());
    }
    refresh();
}

void XoSkillDialog::perform_remove(int row) {
    const Row &r = rows_[row];
    const skills::Scope sc = scope();
    const bool was_mcp = skills::is_known_mcp_install(r.skill_state);
    try {
        const skills::Context ctx = context();
        skills::remove(ctx, *r.agent, sc);
        std::string msg = "Removed the skill for " + std::string(r.agent->name) + ".";
        if (was_mcp && r.agent->mcp_mode == skills::McpMode::Automatic) {
            if (mcp_config::shares_config_with_other_installed_mcp(ctx, *r.agent, sc)) {
                msg += " Kept shared MCP server entry for another installed MCP agent.";
            } else {
                const auto m = mcp_config::unregister_server(ctx, *r.agent, sc);
                if (m.status == mcp_config::Status::NotRegistered)
                    msg += " Removed managed MCP server entry from " + m.display_path + ".";
            }
        } else if (was_mcp && r.agent->mcp_mode == skills::McpMode::ManualUnprobeable) {
            const skills::Scope other_sc = (sc == skills::Scope::Project) ? skills::Scope::Global : skills::Scope::Project;
            if (!skills::is_known_mcp_install(skills::probe(ctx, *r.agent, other_sc)))
                remember_manual_mcp_managed(mcp_config::manual_managed_key(ctx, *r.agent, sc), false);
        }
        message_->set_text(to_godot(msg));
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
