// The editor side of xo. It owns the RPC server, the instance registry entry
// and the main-thread request pump.
#pragma once

#include <cstdint>

#include <godot_cpp/classes/editor_plugin.hpp>

#include "dispatcher.hpp"
#include "xo_debugger_plugin.hpp"
#include "registry.hpp"
#include "xo_server.hpp"

namespace xo {

class XoSkillDialog;

class XoEditorPlugin : public godot::EditorPlugin {
    GDCLASS(XoEditorPlugin, godot::EditorPlugin)

public:
    void _enter_tree() override;
    void _exit_tree() override;
    void _process(double delta) override;
    /// Godot asks for these when it starts a game (see breakpoints.hpp).
    godot::PackedStringArray _get_breakpoints() const override;

    const InstanceDescriptor &descriptor() const { return descriptor_; }
    Dispatcher &dispatcher() { return dispatcher_; }
    XoServer &server() { return server_; }
    XoDebuggerPlugin &debugger() { return **debugger_; }

    /// Quits the editor after the pending replies are sent.
    void request_quit();

protected:
    static void _bind_methods() {}

private:
    void start();
    void stop();
    void keep_awake();
    void flush_log();
    void check_registration();
    void show_skill_dialog();

    godot::Ref<XoDebuggerPlugin> debugger_;
    XoServer server_;
    XoServer::Config server_config_;
    Dispatcher dispatcher_;
    InstanceDescriptor descriptor_;
    /// Held while the editor runs. Other processes use it to see that we are alive.
    registry::NameLock name_lock_;
    std::uint64_t next_registration_check_msec_ = 0;
    bool started_ = false;
    XoSkillDialog *skill_dialog_ = nullptr;
    int quit_countdown_ = -1;

    // Unfocused editors sleep up to 100 ms per frame. While requests arrive,
    // the sleep is lowered (see RemoteControlMainLoopWake.swift).
    std::uint64_t awake_until_msec_ = 0;
    int saved_sleep_usec_ = -1;
};

} // namespace xo
