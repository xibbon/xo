// Project > Tools > "Install AI Agent Skills...": installs the godot-xo skill
// and manages automatic MCP server registration for coding agents.
// The editor version of `xo skill` (see libxo/skills.hpp, libxo/mcp_config.hpp)
// and of Xogot's AISettingsView.swift.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include <godot_cpp/classes/accept_dialog.hpp>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/confirmation_dialog.hpp>
#include <godot_cpp/classes/file_dialog.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/menu_button.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/classes/panel_container.hpp>
#include <godot_cpp/classes/scroll_container.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/text_edit.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/v_box_container.hpp>

#include "mcp_config.hpp"
#include "skills.hpp"

namespace xo {

/// Modal sheet displaying copyable MCP CLI commands and JSON/TOML/YAML snippets
/// for any supported agent or "Other (.mcp.json)".
class XoMcpSetupDialog : public godot::AcceptDialog {
    GDCLASS(XoMcpSetupDialog, godot::AcceptDialog)

public:
    XoMcpSetupDialog();

    /// Opens the dialog preselected to `agent` (nullptr = "Other (.mcp.json)").
    void open_for(const skills::Context &ctx, const skills::Agent *agent, skills::Scope scope);
    void set_on_closed(std::function<void()> cb) { on_closed_ = std::move(cb); }

protected:
    static void _bind_methods() {}

private:
    void populate_for_selection();
    void refit_root();
    void on_client_selected(int index);
    void on_copy_cli();
    void on_copy_snippet();
    void on_dialog_closed();
    void acknowledge_if_unprobeable();

    skills::Context ctx_;
    skills::Scope scope_ = skills::Scope::Project;
    godot::VBoxContainer *root_ = nullptr;
    godot::OptionButton *client_ = nullptr;
    godot::Label *path_label_ = nullptr;
    godot::VBoxContainer *cli_box_ = nullptr;
    godot::LineEdit *cli_edit_ = nullptr;
    godot::Button *copy_cli_ = nullptr;
    godot::Label *snippet_header_ = nullptr;
    godot::TextEdit *snippet_edit_ = nullptr;
    godot::Button *copy_snippet_ = nullptr;
    godot::Label *notes_label_ = nullptr;
    std::function<void()> on_closed_;
};

class XoSkillDialog : public godot::AcceptDialog {
    GDCLASS(XoSkillDialog, godot::AcceptDialog)

public:
    XoSkillDialog();
    /// Reads the disk again and shows the dialog.
    void open();

protected:
    static void _bind_methods() {}

private:
    enum class PrimaryAction {
        None,
        Install,
        Replace,
        Update,
        RegisterMcp,
        McpSetup,
    };

    enum class PendingOp {
        None,
        Install,
        Reinstall,
        Remove,
    };

    struct Row {
        const skills::Agent *agent = nullptr;
        godot::TextureRect *icon = nullptr;
        godot::Label *name_label = nullptr;
        godot::PanelContainer *badge_panel = nullptr;
        godot::Label *badge_label = nullptr;
        godot::Label *status = nullptr;
        godot::Button *action = nullptr;
        godot::MenuButton *menu = nullptr;
        skills::ProbeResult skill_state;
        mcp_config::ProbeResult mcp_state;
        PrimaryAction primary = PrimaryAction::None;
    };

    skills::Context context(std::optional<skills::Interface> desired = std::nullopt) const;
    skills::Scope scope() const;
    skills::Interface new_install_interface() const;
    void size_and_popup();
    void refit_root();
    void refresh();
    void populate_row_menu(int index);
    void on_scope_selected(int index);
    void on_interface_selected(int index);
    void on_toggle_help();
    void on_primary_action(int row);
    void on_menu_item(int id, int row);
    void on_other_mcp_setup();
    void on_confirmed();
    void on_choose_xo();
    void on_xo_selected(const godot::String &path);
    void probe_row(int row, const skills::Context &ctx, skills::Scope current_scope);
    PrimaryAction compute_primary_action(const Row &row, const skills::Context &ctx, skills::Scope current_scope,
                                         skills::Interface new_iface) const;
    void confirm(int row, PendingOp op, std::optional<skills::Interface> target_iface, const std::string &title,
                 const std::string &button, const std::string &text);
    void perform_install(int row, std::optional<skills::Interface> explicit_iface);
    void perform_register_mcp(int row);
    void perform_remove_mcp(int row);
    void perform_remove(int row);
    void show_message(const std::string &message, bool is_error = false);
    void show_error(const std::string &message);

    godot::VBoxContainer *root_ = nullptr;
    godot::OptionButton *scope_ = nullptr;
    godot::OptionButton *interface_ = nullptr;
    godot::Button *help_toggle_ = nullptr;
    godot::PanelContainer *help_panel_ = nullptr;
    godot::Label *help_text_ = nullptr;
    godot::Label *xo_label_ = nullptr;
    godot::PanelContainer *message_panel_ = nullptr;
    godot::TextureRect *message_icon_ = nullptr;
    godot::Label *message_ = nullptr;
    godot::ScrollContainer *scroll_ = nullptr;
    godot::VBoxContainer *rows_box_ = nullptr;
    godot::ConfirmationDialog *confirm_ = nullptr;
    godot::FileDialog *xo_picker_ = nullptr;
    XoMcpSetupDialog *mcp_setup_ = nullptr;
    godot::Ref<godot::StyleBoxFlat> badge_mcp_style_;
    godot::Ref<godot::StyleBoxFlat> badge_cli_style_;
    godot::Ref<godot::StyleBoxFlat> badge_unknown_style_;
    godot::Ref<godot::StyleBoxFlat> msg_info_style_;
    godot::Ref<godot::StyleBoxFlat> msg_error_style_;
    std::vector<Row> rows_;
    bool help_expanded_ = false;
    /// Pending confirmation dialog state.
    int pending_row_ = -1;
    PendingOp pending_op_ = PendingOp::None;
    std::optional<skills::Interface> pending_iface_;
};

} // namespace xo
