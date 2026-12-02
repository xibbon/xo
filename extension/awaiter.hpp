// Receives the `completed` signal of a GDScriptFunctionState (an awaited
// coroutine), so a handler can finish its reply on a later frame.
#pragma once

#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/core/class_db.hpp>

namespace xo {

class XoAwaiter : public godot::RefCounted {
    GDCLASS(XoAwaiter, godot::RefCounted)

public:
    bool finished = false;
    godot::Variant value;

    void on_completed(const godot::Variant &v) {
        finished = true;
        value = v;
    }

protected:
    static void _bind_methods();
};

} // namespace xo
