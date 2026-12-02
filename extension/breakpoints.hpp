// The breakpoints that xo sets. Godot asks each editor plugin for its
// breakpoints (EditorPlugin._get_breakpoints) when it starts a game, so
// XoEditorPlugin gives these, and a change goes to the running sessions with
// EditorDebuggerSession.set_breakpoint.
//
// xo does not use the gutter of the script editor: it can be an external
// editor, and a closed script has no CodeEdit. The list is in the project
// metadata of the editor settings, so it stays after a restart.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <godot_cpp/variant/packed_string_array.hpp>

namespace xo::breakpoints {

struct Entry {
    std::string path; // res://
    std::int64_t line = 0; // 1-based
    bool enabled = true;
};

std::vector<Entry> load();
void save(const std::vector<Entry> &entries);

/// "res://a.gd:12" for each enabled entry, the format Godot passes to a game.
godot::PackedStringArray enabled_list();

} // namespace xo::breakpoints
