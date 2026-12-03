// Project > Tools > "Install AI Agent Skills...": installs the godot-xo skill
// for coding agents. The editor version of `xo skill` (see libxo/skills.hpp)
// and of Xogot's AISettingsView.swift.
#pragma once

#include <vector>

#include <godot_cpp/classes/accept_dialog.hpp>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/confirmation_dialog.hpp>
#include <godot_cpp/classes/file_dialog.hpp>
#include <godot_cpp/classes/grid_container.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/classes/scroll_container.hpp>

#include "skills.hpp"

namespace xo {

class XoSkillDialog : public godot::AcceptDialog {
    GDCLASS(XoSkillDialog, godot::AcceptDialog)

public:
    XoSkillDialog();
    /// Reads the disk again and shows the dialog.
    void open();

protected:
    static void _bind_methods() {}

private:
    struct Row {
        const skills::Agent *agent = nullptr;
        godot::Label *status = nullptr;
        godot::Button *action = nullptr;
        godot::Button *remove = nullptr;
        skills::Status state = skills::Status::NotInstalled;
    };

    skills::Context context() const;
    skills::Scope scope() const;
    skills::Interface selected_interface() const;
    void size_and_popup();
    void refresh();
    void on_scope_selected(int index);
    void on_interface_selected(int index);
    void on_action(int row);
    void on_remove(int row);
    void on_confirmed();
    void on_choose_xo();
    void on_xo_selected(const godot::String &path);
    skills::ProbeResult probe_row(int row);
    void confirm(int row, bool remove, const std::string &title, const std::string &button, const std::string &text);
    void install_row(int row);
    void remove_row(int row);
    void show_error(const std::string &message);

    godot::OptionButton *scope_ = nullptr;
    godot::OptionButton *interface_ = nullptr;
    godot::Label *xo_label_ = nullptr;
    godot::Label *message_ = nullptr;
    godot::ScrollContainer *scroll_ = nullptr;
    godot::GridContainer *grid_ = nullptr;
    godot::ConfirmationDialog *confirm_ = nullptr;
    godot::FileDialog *xo_picker_ = nullptr;
    std::vector<Row> rows_;
    /// The row and the action that wait for the confirmation dialog.
    int pending_row_ = -1;
    bool pending_remove_ = false;
};

} // namespace xo
