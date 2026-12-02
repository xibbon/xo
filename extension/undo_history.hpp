// Editor undo and redo through the stock editor, and a snapshot of the undo
// position. `editor undo/redo` and `batch` (rollback) use them.
#pragma once

#include <cstdint>

namespace xo {

/// The position in the undo histories of the edited scene and of the global
/// (project) history. Compare two positions to see if an action changed them.
struct HistoryPosition {
    std::int64_t scene_history_id = -1;
    std::int64_t scene_action_index = -1;
    std::int64_t global_action_index = -1;
    std::int64_t scene_version = 0;
    std::int64_t global_version = 0;

    /// Sum of the versions of both histories. Each commit, undo or redo changes it.
    std::int64_t merged_index() const { return scene_version + global_version; }

    bool operator==(const HistoryPosition &o) const {
        return scene_history_id == o.scene_history_id && scene_action_index == o.scene_action_index &&
               global_action_index == o.global_action_index && scene_version == o.scene_version &&
               global_version == o.global_version;
    }
    bool operator!=(const HistoryPosition &o) const { return !(*this == o); }
};

HistoryPosition history_position();

/// Does one Undo (or Redo) the same way as Scene > Undo in the editor menu.
/// The editor then selects the history (scene or global) with the newest
/// action and keeps its own undo stacks correct. Calling UndoRedo::undo() on
/// a history directly would put those stacks out of sync.
/// Fails when the menu item is missing. Returns false when nothing changed.
bool editor_history_step(bool redo);

} // namespace xo
