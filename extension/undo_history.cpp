#include "undo_history.hpp"

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_undo_redo_manager.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/menu_bar.hpp>
#include <godot_cpp/classes/popup_menu.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/shortcut.hpp>
#include <godot_cpp/classes/undo_redo.hpp>
#include <godot_cpp/classes/window.hpp>

#include "editor_util.hpp"

using namespace godot;

namespace xo {

namespace {

/// Finds the Undo (or Redo) item of the editor Scene menu. The item text is
/// translated, so the item is found by the action of its shortcut.
PopupMenu *find_history_menu(bool redo, int32_t &id) {
    const StringName action = redo ? "ui_redo" : "ui_undo";
    Window *root = EditorInterface::get_singleton()->get_base_control()->get_tree()->get_root();
    TypedArray<Node> menus = root->find_children("*", "PopupMenu", true, false);
    for (int64_t m = 0; m < menus.size(); ++m) {
        PopupMenu *menu = Object::cast_to<PopupMenu>(menus[m]);
        // Only the menu bar menus. Text fields have their own Undo items.
        if (menu == nullptr || Object::cast_to<MenuBar>(menu->get_parent()) == nullptr)
            continue;
        for (int32_t i = 0; i < menu->get_item_count(); ++i) {
            Ref<Shortcut> sc = menu->get_item_shortcut(i);
            if (sc.is_null())
                continue;
            Array events = sc->get_events();
            for (int64_t e = 0; e < events.size(); ++e) {
                Ref<InputEvent> ev = events[e];
                if (ev.is_valid() && ev->is_action(action, true)) {
                    id = menu->get_item_id(i);
                    return menu;
                }
            }
        }
    }
    return nullptr;
}

} // namespace

HistoryPosition history_position() {
    EditorUndoRedoManager *manager = undo_redo();
    HistoryPosition pos;
    if (UndoRedo *global = manager->get_history_undo_redo(EditorUndoRedoManager::GLOBAL_HISTORY)) {
        pos.global_action_index = global->get_current_action();
        pos.global_version = static_cast<std::int64_t>(global->get_version());
    }
    if (Node *root = EditorInterface::get_singleton()->get_edited_scene_root()) {
        pos.scene_history_id = manager->get_object_history_id(root);
        if (UndoRedo *scene = manager->get_history_undo_redo(static_cast<int32_t>(pos.scene_history_id))) {
            pos.scene_action_index = scene->get_current_action();
            pos.scene_version = static_cast<std::int64_t>(scene->get_version());
        }
    }
    return pos;
}

bool editor_history_step(bool redo) {
    int32_t id = -1;
    PopupMenu *menu = find_history_menu(redo, id);
    if (menu == nullptr)
        fail(std::string("The editor ") + (redo ? "Redo" : "Undo") + " menu item was not found");
    const HistoryPosition before = history_position();
    menu->emit_signal("id_pressed", id);
    return history_position() != before;
}

} // namespace xo
