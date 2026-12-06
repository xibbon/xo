#include <gdextension_interface.h>

#include <godot_cpp/classes/editor_plugin_registration.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>

#include "awaiter.hpp"
#include "export_bridge.hpp"
#include "skill_dialog.hpp"
#include "xo_debugger_plugin.hpp"
#include "xo_editor_plugin.hpp"
#include "xo_game_agent.hpp"

using namespace godot;

namespace {

void initialize_xo(ModuleInitializationLevel level) {
    if (level == MODULE_INITIALIZATION_LEVEL_SCENE) {
        // The game process loads the same library: the agent installs itself
        // there when the game runs with the remote debugger.
        GDREGISTER_INTERNAL_CLASS(xo::XoAwaiter);
        GDREGISTER_INTERNAL_CLASS(xo::XoGameAgent);
        xo::XoGameAgent::initialize();
    }
    if (level == MODULE_INITIALIZATION_LEVEL_EDITOR) {
        GDREGISTER_INTERNAL_CLASS(xo::XoDebuggerPlugin);
        GDREGISTER_INTERNAL_CLASS(xo::XoExportProbe);
        GDREGISTER_INTERNAL_CLASS(xo::XoReloadPlatform);
        GDREGISTER_INTERNAL_CLASS(xo::XoMcpSetupDialog);
        GDREGISTER_INTERNAL_CLASS(xo::XoSkillDialog);
        GDREGISTER_INTERNAL_CLASS(xo::XoEditorPlugin);
        EditorPlugins::add_by_type<xo::XoEditorPlugin>();
    }
}

void uninitialize_xo(ModuleInitializationLevel level) {
    if (level == MODULE_INITIALIZATION_LEVEL_EDITOR)
        EditorPlugins::remove_by_type<xo::XoEditorPlugin>();
    if (level == MODULE_INITIALIZATION_LEVEL_SCENE)
        xo::XoGameAgent::uninitialize();
}

} // namespace

extern "C" {

GDExtensionBool GDE_EXPORT xo_library_init(GDExtensionInterfaceGetProcAddress get_proc_address,
                                           GDExtensionClassLibraryPtr library,
                                           GDExtensionInitialization *initialization) {
    GDExtensionBinding::InitObject init(get_proc_address, library, initialization);
    init.register_initializer(initialize_xo);
    init.register_terminator(uninitialize_xo);
    init.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);
    return init.init();
}
}
