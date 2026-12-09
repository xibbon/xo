#include "xo_editor_plugin.hpp"

#include <chrono>
#include <filesystem>

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_settings.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "breakpoints.hpp"
#include "export_bridge.hpp"
#include "godot_util.hpp"
#include "handlers/handlers.hpp"
#include "log_capture.hpp"
#include "paths.hpp"
#include "skill_dialog.hpp"

using namespace godot;

namespace xo {

namespace {

constexpr int kAwakeSleepUsec = 7000;
constexpr std::uint64_t kAwakeHoldMsec = 2000;
constexpr std::uint64_t kPumpBudgetUsec = 8000;
constexpr std::uint64_t kRegistrationCheckMsec = 5000;
constexpr const char *kSkillMenuItem = "Install AI Agent Skills...";

String editor_setting(const char *name, const String &fallback) {
    Ref<EditorSettings> settings = EditorInterface::get_singleton()->get_editor_settings();
    if (settings.is_null())
        return fallback;
    if (!settings->has_setting(name)) {
        settings->set_setting(name, fallback);
        settings->set_initial_value(name, fallback, false);
    }
    return settings->get_setting(name);
}

} // namespace

void XoEditorPlugin::_enter_tree() {
    // Release packages ship Linux/Windows CLI executables obfuscated in
    // addons/xo/bin/libruntime.<platform>.{so,dll}. Reverse and install this
    // host's CLI into addons/xo/cli/<platform>/xo[.exe], and restore +x if zip
    // extraction stripped Unix execute bits.
    const std::filesystem::path addon_dir =
        u8path(to_std(ProjectSettings::get_singleton()->globalize_path("res://addons/xo")));
    std::string unpack_error;
    ensure_bundled_cli_unpacked(addon_dir, &unpack_error);
    if (!unpack_error.empty())
        UtilityFunctions::push_warning(to_godot("xo: failed to unpack bundled CLI: " + unpack_error));
    start();
    set_process(true);
    add_tool_menu_item(kSkillMenuItem, callable_mp(this, &XoEditorPlugin::show_skill_dialog));
}

void XoEditorPlugin::show_skill_dialog() {
    if (!skill_dialog_) {
        skill_dialog_ = memnew(XoSkillDialog);
        EditorInterface::get_singleton()->get_base_control()->add_child(skill_dialog_);
    }
    skill_dialog_->open();
}

PackedStringArray XoEditorPlugin::_get_breakpoints() const { return breakpoints::enabled_list(); }

void XoEditorPlugin::_exit_tree() {
    remove_tool_menu_item(kSkillMenuItem);
    if (skill_dialog_) {
        skill_dialog_->queue_free();
        skill_dialog_ = nullptr;
    }
    stop();
    export_bridge::detach(this);
    // The debugger plugin stays while the editor registers again (see
    // check_registration), so a running game keeps its session.
    if (debugger_.is_valid()) {
        remove_debugger_plugin(debugger_);
        debugger_.unref();
    }
}

void XoEditorPlugin::start() {
    if (started_)
        return;
    std::string error;

    const std::string preferred = get_env("XO_INSTANCE_NAME").value_or("");
    registry::NameLock lock = registry::reserve_name(preferred, &error);
    if (!lock.held()) {
        UtilityFunctions::push_error(to_godot("xo: " + error));
        return;
    }
    const std::string name = lock.name();

    OS *os = OS::get_singleton();
    Dictionary version = Engine::get_singleton()->get_version_info();

    descriptor_.name = name;
    descriptor_.pid = os->get_process_id();
    descriptor_.launch_kind = get_env("XO_LAUNCH_KIND").value_or("editor");
    descriptor_.project_path = normalize_path(to_std(ProjectSettings::get_singleton()->globalize_path("res://")));
    descriptor_.godot_version = to_std(String(version["string"]));
    descriptor_.extension_version = kExtensionVersion;
    descriptor_.protocol_version = kProtocolVersion;
    descriptor_.application_path = to_std(os->get_executable_path());
    descriptor_.endpoint = "unix:" + path_string(registry::socket_path(name));
    descriptor_.token = registry::generate_token();
    descriptor_.started_at = static_cast<std::int64_t>(Time::get_singleton()->get_unix_time_from_system());
    descriptor_.headless = DisplayServer::get_singleton()->get_name() == String("headless");

    XoServer::Config config;
    config.unix_path = path_string(registry::socket_path(name));
    config.local_token = descriptor_.token;

    // Optional remote access: "host:port". The environment variable wins so
    // tests and containers do not need to change editor settings.
    std::string tcp = get_env("XO_TCP_LISTEN").value_or(to_std(editor_setting("xo/network/tcp_listen", "")));
    if (!tcp.empty()) {
        const auto colon = tcp.rfind(':');
        if (colon != std::string::npos) {
            config.tcp_host = tcp.substr(0, colon);
            config.tcp_port = std::atoi(tcp.substr(colon + 1).c_str());
            std::string token = get_env("XO_TCP_TOKEN").value_or(to_std(editor_setting("xo/network/token", "")));
            if (token.empty()) {
                token = registry::generate_token();
                EditorInterface::get_singleton()->get_editor_settings()->set_setting("xo/network/token",
                                                                                       to_godot(token));
            }
            config.tcp_token = token;
        } else {
            UtilityFunctions::push_warning(to_godot("xo: ignoring tcp_listen value '" + tcp + "', expected host:port"));
        }
    }

    LogCapture::get().start();
    if (debugger_.is_null()) {
        debugger_.instantiate();
        add_debugger_plugin(debugger_);
    }
    register_handlers(*this);
    config.topics = dispatcher_.topics();

    if (!server_.start(config, &error)) {
        UtilityFunctions::push_error(to_godot("xo: cannot start server: " + error));
        registry::remove_instance(lock);
        return;
    }
    server_config_ = config;
    if (!config.tcp_host.empty()) {
        if (config.tcp_host != "127.0.0.1" && config.tcp_host != "localhost" && config.tcp_host != "::1")
            UtilityFunctions::push_warning(
                to_godot("xo: remote control listens on " + tcp + ". Anyone with the token can control this editor."));
        UtilityFunctions::print(to_godot("xo: TCP listener on " + config.tcp_host + ":" +
                                         std::to_string(server_.tcp_port())));
    }

    json hello = instance_info_json(descriptor_);
    hello["capabilities"] = dispatcher_.methods();
    hello["topics"] = dispatcher_.topics();
    // Request fields that an older extension ignores. A client checks this
    // list before it sends one of them (the protocol version stays 1).
    hello["features"] = json::array({"file_inline"});
    server_.set_hello_result(hello);

    if (!registry::write_descriptor(descriptor_, &error)) {
        UtilityFunctions::push_error(to_godot("xo: " + error));
        server_.stop();
        registry::remove_instance(lock);
        return;
    }
    name_lock_ = std::move(lock);
    next_registration_check_msec_ = Time::get_singleton()->get_ticks_msec() + kRegistrationCheckMsec;
    started_ = true;
    UtilityFunctions::print(to_godot("xo: instance " + name + " ready (" + descriptor_.endpoint + ")"));
}

void XoEditorPlugin::stop() {
    if (!started_)
        return;
    started_ = false;
    server_.stop();
    registry::remove_instance(name_lock_);
    LogCapture::get().stop();
    if (saved_sleep_usec_ >= 0) {
        OS::get_singleton()->set_low_processor_usage_mode_sleep_usec(saved_sleep_usec_);
        saved_sleep_usec_ = -1;
    }
}

void XoEditorPlugin::keep_awake() {
    OS *os = OS::get_singleton();
    awake_until_msec_ = Time::get_singleton()->get_ticks_msec() + kAwakeHoldMsec;
    if (saved_sleep_usec_ < 0) {
        saved_sleep_usec_ = os->get_low_processor_usage_mode_sleep_usec();
        if (saved_sleep_usec_ > kAwakeSleepUsec)
            os->set_low_processor_usage_mode_sleep_usec(kAwakeSleepUsec);
    }
}

void XoEditorPlugin::flush_log() {
    for (const auto &line : server_.take_log())
        UtilityFunctions::print(to_godot(line));
}

void XoEditorPlugin::check_registration() {
    const std::uint64_t now = Time::get_singleton()->get_ticks_msec();
    if (now < next_registration_check_msec_)
        return;
    next_registration_check_msec_ = now + kRegistrationCheckMsec;

    // macOS can empty ~/Library/Caches when disk space is low, and a user can
    // delete the runtime directory. Put back what is missing.
    const std::string &name = descriptor_.name;
    if (!name_lock_.still_owned()) {
        // Without the lock file another process can take our name, so we
        // register again from the start. This also makes a new token.
        UtilityFunctions::push_warning(to_godot("xo: the lock file of " + name + " is gone; registering again"));
        stop();
        start();
        return;
    }
    std::string error;
    std::error_code ec;
    if (!registry::entry_exists(registry::socket_path(name))) {
        UtilityFunctions::push_warning(to_godot("xo: the socket of " + name + " is gone; listening again"));
        server_.stop();
        if (!server_.start(server_config_, &error)) {
            UtilityFunctions::push_error(to_godot("xo: cannot start server: " + error));
            stop();
            return;
        }
    }
    if (!std::filesystem::exists(registry::descriptor_path(name), ec)) {
        UtilityFunctions::push_warning(to_godot("xo: the descriptor of " + name + " is gone; writing it again"));
        if (!registry::write_descriptor(descriptor_, &error))
            UtilityFunctions::push_error(to_godot("xo: " + error));
    }
}

void XoEditorPlugin::request_quit() {
    // Give the I/O thread a few frames to send the reply first.
    quit_countdown_ = 5;
}

void XoEditorPlugin::_process(double) {
    if (!started_)
        return;
    flush_log();
    LogCapture::get().drain();

    const auto start = std::chrono::steady_clock::now();
    IncomingRequest request;
    while (server_.pop(request)) {
        keep_awake();
        dispatcher_.dispatch(server_, request);
        // `editor output --follow` polls, so debugConsole must not move the
        // error baseline for everyone else (the same rule as Swift).
        if (request.method != "ping" && request.method != "info" && request.method != "debugConsole")
            LogCapture::get().set_error_baseline(LogCapture::get().next_seq());
        const auto spent =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
        if (static_cast<std::uint64_t>(spent) > kPumpBudgetUsec)
            break;
    }
    debugger_->tick();
    dispatcher_.tick();
    check_registration();

    if (saved_sleep_usec_ >= 0 && Time::get_singleton()->get_ticks_msec() > awake_until_msec_) {
        OS *os = OS::get_singleton();
        // Restore only if nobody else changed it meanwhile (for example, a focus change).
        if (os->get_low_processor_usage_mode_sleep_usec() == kAwakeSleepUsec)
            os->set_low_processor_usage_mode_sleep_usec(saved_sleep_usec_);
        saved_sleep_usec_ = -1;
    }

    if (quit_countdown_ > 0 && --quit_countdown_ == 0) {
        stop();
        get_tree()->quit();
    }
}

} // namespace xo
