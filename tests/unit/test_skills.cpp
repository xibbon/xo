// The agent skill installer (port of Xogot's AIToolsTests).
#include <doctest.h>

#include <filesystem>
#include <fstream>
#include <random>
#include <set>

#include "paths.hpp"
#include "skills.hpp"

namespace fs = std::filesystem;
using namespace xo;
using namespace xo::skills;

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("xo-skill-test-" + std::to_string(rd()));
        fs::create_directories(path);
        path = fs::canonical(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write(const fs::path &p, const std::string &text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

const char *kSkill = "---\n"
                     "name: godot-xo\n"
                     "metadata:\n"
                     "  xo-version: \"{{xo_version}}\"\n"
                     "---\n"
                     "Run {{xo}} list.<!--xo-path-only--> Use the full path.<!--xo-quoted-only--> Keep the quotes."
                     "<!--/xo-quoted-only--><!--/xo-path-only-->"
                     "<!--xo-name-only--> xo is on PATH.<!--/xo-name-only-->\n";

std::string read(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Fixture {
    TempDir tmp;
    Context ctx;
    fs::path dir;
    Fixture() {
        const fs::path src = tmp.path / "source" / "godot-xo";
        write(src / "SKILL.md", kSkill);
        write(src / "references" / "a.md", "Call {{xo}} scene open.\n");
        write(src / "assets" / "icon.svg", "<svg>{{xo}}</svg>");
        write(src / ".DS_Store", "junk");
        write(tmp.path / "home" / ".keep", "");
        write(tmp.path / "game" / "project.godot", "");
        ctx.source_dir = src;
        ctx.xo_path = "/opt/xo/bin/xo";
        ctx.version = "0.2.0";
        ctx.home = tmp.path / "home";
        ctx.project_root = tmp.path / "game";
        dir = tmp.path / "game" / ".claude" / "skills" / "godot-xo";
    }
    const Agent &claude() const { return *find_agent("claude"); }
    Status status(const Context &c) const { return probe(c, claude(), Scope::Project).status; }
    Status status() const { return status(ctx); }
};

} // namespace

TEST_CASE("render selects the path or name form, then substitutes") {
    const std::string path_form = render_markdown(kSkill, "/opt/xo", "1.0");
    CHECK(path_form.find("xo-version: \"1.0\"") != std::string::npos);
    CHECK(path_form.find("Run /opt/xo list. Use the full path.\n") != std::string::npos);
    CHECK(path_form.find("<!--") == std::string::npos);

    const std::string quoted = render_markdown(kSkill, "'/my apps/xo'", "1.0");
    CHECK(quoted.find("Run '/my apps/xo' list. Use the full path. Keep the quotes.\n") != std::string::npos);

    const std::string name_form = render_markdown(kSkill, "xo", "1.0");
    CHECK(name_form.find("Run xo list. xo is on PATH.\n") != std::string::npos);
    CHECK(name_form.find("<!--") == std::string::npos);
}

TEST_CASE("render copies files that are not Markdown") {
    FileMap src = {{"SKILL.md", "{{xo}}"}, {"assets/icon.svg", "{{xo}}"}};
    FileMap out = render_skill(src, "/x", "1");
    CHECK(out["SKILL.md"] == "/x");
    CHECK(out["assets/icon.svg"] == "{{xo}}");
}

TEST_CASE("an unclosed inline marker stays visible") {
    CHECK(render_markdown("a<!--xo-path-only-->b\nc", "/x", "1") == "a<!--xo-path-only-->b\nc");
}

TEST_CASE("shell_quote leaves safe paths and quotes the others") {
    CHECK(shell_quote("/usr/local/bin/xo", false) == "/usr/local/bin/xo");
    CHECK(shell_quote("/Apps/My xo/xo", false) == "'/Apps/My xo/xo'");
    CHECK(shell_quote("/a'b/xo", false) == "'/a'\\''b/xo'");
    // Windows: cmd does not know single quotes.
    CHECK(shell_quote("C:\\Tools\\xo.exe", true) == "C:/Tools/xo.exe");
    CHECK(shell_quote("C:\\Users\\John Smith\\xo.exe", true) == "\"C:/Users/John Smith/xo.exe\"");
    CHECK(shell_quote("C:\\a $b\\xo.exe", true) == "'C:/a $b/xo.exe'");
}

TEST_CASE("content_hash finds a change, and ignores the line-end form") {
    CHECK(content_hash("a\nb\n") == content_hash("a\r\nb\r\n"));
    CHECK(content_hash("a\nb\n") != content_hash("a\nc\n"));
    CHECK(content_hash("") != content_hash("\n"));
}

TEST_CASE("versions") {
    CHECK(version_older("0.1.0", "0.2.0"));
    CHECK(version_older("1.9", "1.10"));
    CHECK(!version_older("1.10", "1.9"));
    CHECK(!version_older("1.0", "1.0.0"));
    CHECK(version_older("1.2.0-preview", "1.2.0"));
    CHECK(!version_older("1.2.0", "1.2.0-preview"));
    CHECK(!version_older("1.2.0-preview", "1.2.0-preview"));
    CHECK(version_older("1.2.0-preview.1", "1.2.0-preview.2"));
    CHECK(version_older("1.1.0", "1.2.0-preview"));
}

TEST_CASE("the catalog has unique ids, and Cursor has no global folder") {
    std::set<std::string> ids;
    for (const auto &a : agents())
        CHECK(ids.insert(a.id).second);
    CHECK(find_agent("cursor")->global_dir == nullptr);
    CHECK(!find_agent("nope"));
}

TEST_CASE("install, change, replace and remove") {
    Fixture f;
    const fs::path &dir = f.dir;

    auto r = probe(f.ctx, f.claude(), Scope::Project);
    CHECK(r.status == Status::NotInstalled);
    CHECK(r.directory == dir);

    r = install(f.ctx, f.claude(), Scope::Project);
    CHECK(r.status == Status::Current);
    CHECK(r.installed_version == "0.2.0");
    CHECK(r.installed_xo_command == "/opt/xo/bin/xo");
    CHECK(fs::is_regular_file(dir / "references" / "a.md"));
    CHECK(fs::is_regular_file(dir / kManifestFile));
    CHECK(!fs::exists(dir / ".DS_Store"));

    // A hidden file from Finder is not a change.
    write(dir / ".DS_Store", "x");
    CHECK(f.status() == Status::Current);

    // The xo executable moved.
    Context moved = f.ctx;
    moved.xo_path = "/new/xo";
    r = probe(moved, f.claude(), Scope::Project);
    CHECK(r.status == Status::ForOtherXo);
    CHECK(r.installed_xo_command == "/opt/xo/bin/xo");

    // A newer xo ships a newer skill.
    Context newer = f.ctx;
    newer.version = "0.3.0";
    CHECK(f.status(newer) == Status::Outdated);
    // An older xo finds the skill of a newer xo. That is not a user change.
    Context older = f.ctx;
    older.version = "0.1.0";
    CHECK(f.status(older) == Status::Newer);
    CHECK(install_needs_force(Status::Newer));
    CHECK(!remove_needs_force(Status::Newer));

    // A user edit. It comes before the version: an update must not delete it.
    write(dir / "references" / "mine.md", "notes");
    CHECK(f.status() == Status::Modified);
    CHECK(f.status(newer) == Status::Modified);
    CHECK(f.status(older) == Status::Modified);
    CHECK(f.status(moved) == Status::Modified);
    fs::remove(dir / "references" / "mine.md");
    CHECK(f.status() == Status::Current);
    write(dir / "references" / "a.md", "my text\n");
    CHECK(f.status(newer) == Status::Modified);
    CHECK(install_needs_force(Status::Modified));
    CHECK(remove_needs_force(Status::Modified));

    // Install replaces the whole tree and leaves no staging folders.
    write(dir / "references" / "mine.md", "notes");
    r = install(f.ctx, f.claude(), Scope::Project);
    CHECK(r.status == Status::Current);
    CHECK(!fs::exists(dir / "references" / "mine.md"));
    for (const auto &e : fs::directory_iterator(dir.parent_path()))
        CHECK(e.path().filename() == "godot-xo");

    remove(f.ctx, f.claude(), Scope::Project);
    CHECK(!fs::exists(dir));
    CHECK(f.status() == Status::NotInstalled);
}

TEST_CASE("a folder that xo did not install is not free to replace") {
    Fixture f;
    // An empty folder has nothing to lose.
    fs::create_directories(f.dir);
    CHECK(f.status() == Status::NotInstalled);
    // Files of the user, with no SKILL.md.
    write(f.dir / "notes.txt", "mine");
    CHECK(f.status() == Status::Modified);
    fs::remove(f.dir / "notes.txt");
    // A hidden file of the user also counts.
    write(f.dir / ".notes", "mine");
    CHECK(f.status() == Status::Modified);
}

TEST_CASE("without a manifest, only an exact copy of the shipped skill is current") {
    Fixture f;
    install(f.ctx, f.claude(), Scope::Project);
    fs::remove(f.dir / kManifestFile);
    CHECK(f.status() == Status::Current);
    Context newer = f.ctx;
    newer.version = "0.3.0";
    CHECK(f.status(newer) == Status::Modified);
    write(f.dir / kManifestFile, "not json");
    CHECK(f.status() == Status::Current);
    CHECK(f.status(newer) == Status::Modified);
}

TEST_CASE("the same version with other shipped files is outdated") {
    Fixture f;
    install(f.ctx, f.claude(), Scope::Project);
    write(f.ctx.source_dir / "references" / "a.md", "New text for {{xo}}.\n");
    CHECK(f.status() == Status::Outdated);
    // A file that the source no longer has.
    install(f.ctx, f.claude(), Scope::Project);
    fs::remove(f.ctx.source_dir / "references" / "a.md");
    CHECK(f.status() == Status::Outdated);
    CHECK(!fs::exists(install(f.ctx, f.claude(), Scope::Project).directory / "references" / "a.md"));
}

TEST_CASE("probe and remove do not need the shipped skill") {
    Fixture f;
    install(f.ctx, f.claude(), Scope::Project);
    f.ctx.source_dir = f.tmp.path / "nothing";
    CHECK(f.status() == Status::Current);
    write(f.dir / "mine.md", "notes");
    CHECK(f.status() == Status::Modified);
    remove(f.ctx, f.claude(), Scope::Project);
    CHECK(f.status() == Status::NotInstalled);
}

TEST_CASE("the name form and the path form of the same xo agree") {
    Fixture f;
    // The dialog found no xo: the skill runs "xo".
    Context unknown = f.ctx;
    unknown.xo_path.clear();
    CHECK(xo_command(unknown, Scope::Project) == "xo");
    auto r = install(unknown, f.claude(), Scope::Project);
    CHECK(r.status == Status::Current);
    CHECK(r.installed_xo_command == "xo");
    CHECK(read(f.dir / "SKILL.md").find("Run xo list. xo is on PATH.") != std::string::npos);

    // The CLI knows its path. "xo" on PATH is another program, or nothing.
    CHECK(f.status() == Status::ForOtherXo);
    // "xo" on PATH is this xo: the installed skill is correct.
    Context on_path = f.ctx;
    on_path.xo_on_path = true;
    CHECK(probe(on_path, f.claude(), Scope::Global).status == Status::NotInstalled);
    CHECK(f.status(on_path) == Status::Current);

    // A path form, and a context that has no xo: the path does not run.
    install(f.ctx, f.claude(), Scope::Project);
    CHECK(f.status(unknown) == Status::ForOtherXo);
}

TEST_CASE("the project scope uses the name when xo is on PATH") {
    Fixture f;
    f.ctx.xo_on_path = true;
    CHECK(xo_command(f.ctx, Scope::Project) == "xo");
    CHECK(xo_command(f.ctx, Scope::Global) == "/opt/xo/bin/xo");
    install(f.ctx, f.claude(), Scope::Project);
    CHECK(read(f.dir / "SKILL.md").find("/opt/xo") == std::string::npos);
    CHECK(read(f.dir / kManifestFile).find("/opt/xo") == std::string::npos);
    auto r = install(f.ctx, f.claude(), Scope::Global);
    CHECK(r.status == Status::Current);
    CHECK(read(r.directory / "SKILL.md").find("Run /opt/xo/bin/xo list.") != std::string::npos);
    // An installed path form of the same xo stays current.
    f.ctx.xo_on_path = false;
    install(f.ctx, f.claude(), Scope::Project);
    f.ctx.xo_on_path = true;
    CHECK(f.status() == Status::Current);
}

TEST_CASE("a link and its target are the same xo") {
    Fixture f;
    const fs::path target = f.tmp.path / "cellar" / "xo";
    const fs::path link = f.tmp.path / "bin-xo";
    write(target, "#!/bin/sh\n");
    std::error_code ec;
    fs::permissions(target, fs::perms::owner_all, ec);
    fs::create_symlink(target, link, ec);
    if (ec)
        return; // no symlink permission (Windows without developer mode)
    CHECK(same_executable(link, target));
    CHECK(!same_executable(link, f.tmp.path / "other"));
    f.ctx.xo_path = link;
    install(f.ctx, f.claude(), Scope::Project);
    // The skill has the quoted form of the path ('/' separators on Windows).
    CHECK(read(f.dir / "SKILL.md").find(shell_quote(path_string(link))) != std::string::npos);
    f.ctx.xo_path = target;
    CHECK(f.status() == Status::Current);
    // A context with no xo keeps a path that still runs.
    f.ctx.xo_path.clear();
    CHECK(f.status() == Status::Current);
}

TEST_CASE("global scope uses the home folder, and Cursor has none") {
    Fixture f;
    auto r = install(f.ctx, *find_agent("opencode"), Scope::Global);
    CHECK(r.status == Status::Current);
    CHECK(fs::is_regular_file(f.ctx.home / ".config" / "opencode" / "skills" / "godot-xo" / "SKILL.md"));

    r = probe(f.ctx, *find_agent("cursor"), Scope::Global);
    CHECK(r.status == Status::ScopeUnavailable);
    CHECK_THROWS_AS(install(f.ctx, *find_agent("cursor"), Scope::Global), SkillError);
}

TEST_CASE("project scope needs a project") {
    Fixture f;
    f.ctx.project_root.reset();
    CHECK(probe(f.ctx, f.claude(), Scope::Project).status == Status::ScopeUnavailable);
}

TEST_CASE("a symlinked skills folder that leaves the allowed roots is refused") {
    Fixture f;
    const fs::path outside = f.tmp.path / "outside";
    fs::create_directories(outside);
    fs::create_directories(f.ctx.project_root.value() / ".claude");
    std::error_code ec;
    fs::create_directory_symlink(outside, f.ctx.project_root.value() / ".claude" / "skills", ec);
    if (ec)
        return; // no symlink permission (Windows without developer mode)
    CHECK(probe(f.ctx, f.claude(), Scope::Project).status == Status::ScopeUnavailable);
    CHECK_THROWS_AS(install(f.ctx, f.claude(), Scope::Project), SkillError);
    CHECK(fs::is_empty(outside));
}

TEST_CASE("the Xogot skill next to ours is reported and kept") {
    Fixture f;
    const fs::path base = f.ctx.project_root.value() / ".claude" / "skills";
    write(base / "xogot-game-design" / "SKILL.md", "---\nx-xogot-version: 1.7.4\n---\n");
    auto r = install(f.ctx, f.claude(), Scope::Project);
    CHECK(r.xogot_skill_present);
    remove(f.ctx, f.claude(), Scope::Project);
    CHECK(fs::is_regular_file(base / "xogot-game-design" / "SKILL.md"));
}

TEST_CASE("a missing shipped skill is an error for install") {
    Fixture f;
    f.ctx.source_dir = f.tmp.path / "nothing";
    CHECK_THROWS_AS(install(f.ctx, f.claude(), Scope::Project), SkillError);
}

TEST_CASE("render_markdown handles bundled and direct blocks cleanly") {
    const std::string tpl =
        "Intro. <!--xo-direct-only--><!--xo-path-only-->Run {{xo}}.<!--/xo-path-only-->"
        "<!--xo-name-only-->Run `xo`.<!--/xo-name-only--> <!--/xo-direct-only-->Tail.\n"
        "<!--xo-bundled-only-->\n"
        "\n"
        "### Running `xo`\n"
        "Use addons/xo/cli/, else <!--xo-path-only-->`xo` or {{xo}}<!--/xo-path-only-->"
        "<!--xo-name-only-->`xo`<!--/xo-name-only-->.\n"
        "<!--/xo-bundled-only-->\n"
        "\n"
        "### Next\n";

    const std::string bundled_portable = render_markdown(tpl, "xo", "1.0", true);
    CHECK(bundled_portable == "Intro. Tail.\n\n### Running `xo`\nUse addons/xo/cli/, else `xo`.\n\n### Next\n");

    const std::string bundled_fallback = render_markdown(tpl, "/opt/xo", "1.0", true);
    CHECK(bundled_fallback == "Intro. Tail.\n\n### Running `xo`\nUse addons/xo/cli/, else `xo` or /opt/xo.\n\n### Next\n");

    const std::string direct_path = render_markdown(tpl, "/opt/xo", "1.0", false);
    CHECK(direct_path == "Intro. Run /opt/xo. Tail.\n\n### Next\n");

    const std::string direct_name = render_markdown(tpl, "xo", "1.0", false);
    CHECK(direct_name == "Intro. Run `xo`. Tail.\n\n### Next\n");

    // CRLF line endings behave the same way.
    const std::string crlf = "A.\r\n<!--xo-bundled-only-->\r\nB.\r\n<!--/xo-bundled-only-->\r\nC.\r\n";
    CHECK(render_markdown(crlf, "xo", "1.0", true) == "A.\r\nB.\r\nC.\r\n");
    CHECK(render_markdown(crlf, "xo", "1.0", false) == "A.\r\nC.\r\n");
}

TEST_CASE("bundled project skill is portable across machines and OSes") {
    Fixture f;
    const std::string bundled_tpl =
        "---\nname: godot-xo\nmetadata:\n  xo-version: \"{{xo_version}}\"\n---\n"
        "Intro. <!--xo-direct-only-->Run {{xo}}. <!--/xo-direct-only-->Body.\n"
        "<!--xo-bundled-only-->\n"
        "Use addons/xo/cli/ or <!--xo-path-only-->{{xo}}<!--/xo-path-only--><!--xo-name-only-->`xo`<!--/xo-name-only-->.\n"
        "<!--/xo-bundled-only-->\n";
    write(f.ctx.source_dir / "SKILL.md", bundled_tpl);
    write(f.ctx.source_dir / "references" / "a.md", "Call xo.\n");

    const fs::path addon = f.ctx.project_root.value() / "addons" / "xo";
    write(addon / "xo.gdextension", "[configuration]\n");

    // Another platform's binary alone must NOT activate bundled mode on this host.
    const std::string other_plat = std::string(host_cli_platform()) == "linux-x86_64" ? "windows-x86_64" : "linux-x86_64";
    const std::string other_exe = other_plat.rfind("windows-", 0) == 0 ? "xo.exe" : "xo";
    write(addon / "cli" / other_plat / other_exe, "stub");
    CHECK(!has_bundled_cli(f.ctx.project_root.value()));

    // Adding the host platform's binary activates bundled mode.
    const fs::path host_bin = addon / bundled_cli_relative_path();
    write(host_bin, "#!/bin/sh\n");
    ensure_executable(host_bin);
    CHECK(has_bundled_cli(f.ctx.project_root.value()));
    CHECK(is_bundled_cli_path(host_bin));
    CHECK(is_bundled_cli_path(addon / "cli" / other_plat / other_exe));
    CHECK(!is_bundled_cli_path(f.tmp.path / "elsewhere" / "xo"));

    // Machine A installs a bundled project skill.
    Context mac = f.ctx;
    mac.bundled_cli = true;
    mac.xo_path = host_bin;
    auto r = install(mac, f.claude(), Scope::Project);
    CHECK(r.status == Status::Current);
    CHECK(r.installed_xo_command == "bundled (addons/xo/cli)");
    const std::string skill_text = read(f.dir / "SKILL.md");
    CHECK(skill_text.find("Use addons/xo/cli/ or `xo`.") != std::string::npos);
    CHECK(skill_text.find(host_cli_platform()) == std::string::npos);
    CHECK(read(f.dir / kManifestFile).find("\"bundled\": true") != std::string::npos);
    CHECK(read(f.dir / kManifestFile).find(host_cli_platform()) == std::string::npos);

    // Machine B opens the same project: skill is Current with zero diff.
    Context win = f.ctx;
    win.bundled_cli = true;
    win.xo_path = addon / "cli" / "windows-x86_64" / "xo.exe";
    CHECK(probe(win, f.claude(), Scope::Project).status == Status::Current);

    // Switching a project from non-bundled to bundled reports ForOtherXo.
    Context non_bundled = f.ctx;
    non_bundled.bundled_cli = false;
    CHECK(probe(non_bundled, f.claude(), Scope::Project).status == Status::ForOtherXo);

    // Global scope keeps the absolute fallback path, stays Current across
    // bundled/non-bundled working directories, and accepts a working fallback
    // when probed from a bundled context—while still reporting ForOtherXo when
    // a new standalone xo replaces an old one that remains on disk.
    const fs::path external_xo = f.tmp.path / "external" / "xo";
    const fs::path newer_external_xo = f.tmp.path / "external-new" / "xo";
    write(external_xo, "#!/bin/sh\n");
    write(newer_external_xo, "#!/bin/sh\n");
    ensure_executable(external_xo);
    ensure_executable(newer_external_xo);
    Context ext = f.ctx;
    ext.bundled_cli = false;
    ext.xo_path = external_xo;
    auto g = install(ext, f.claude(), Scope::Global);
    CHECK(g.status == Status::Current);
    CHECK(read(g.directory / "SKILL.md").find(shell_quote(path_string(external_xo))) != std::string::npos);
    CHECK(read(g.directory / kManifestFile).find("\"bundled\": true") != std::string::npos);
    // Probing from a bundled project (e.g. editor dialog) still sees Current.
    CHECK(probe(mac, f.claude(), Scope::Global).status == Status::Current);
    // Probing from a different standalone xo reports ForOtherXo even if the old one still runs.
    Context ext_moved = ext;
    ext_moved.xo_path = newer_external_xo;
    CHECK(probe(ext_moved, f.claude(), Scope::Global).status == Status::ForOtherXo);
    // If the installed fallback executable is deleted, bundled probe also reports ForOtherXo.
    fs::remove(external_xo);
    CHECK(probe(mac, f.claude(), Scope::Global).status == Status::ForOtherXo);
}

TEST_CASE("bundled host path helpers and ensure_executable") {
    TempDir tmp;
    const std::string plat = host_cli_platform();
    CHECK(!plat.empty());
    const fs::path rel = bundled_cli_relative_path();
    CHECK(!rel.empty());

    const fs::path addon = tmp.path / "addons" / "xo";
    CHECK(!find_bundled_cli(addon).has_value());
    const fs::path exe = addon / rel;
    write(exe, "#!/bin/sh\n");
    auto found = find_bundled_cli(addon);
    REQUIRE(found.has_value());
    CHECK(*found == exe);
#ifndef _WIN32
    std::error_code ec;
    // 0600 -> 0700: do not add group or others execute bits when read bits are absent.
    fs::permissions(exe, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    CHECK(!is_executable(exe));
    CHECK(ensure_executable(exe));
    CHECK(is_executable(exe));
    const fs::perms p600 = fs::status(exe, ec).permissions();
    CHECK((p600 & fs::perms::group_exec) == fs::perms::none);
    CHECK((p600 & fs::perms::others_exec) == fs::perms::none);

    // 0644 -> 0755: copy execute bits for group and others when readable.
    fs::permissions(exe, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read,
                    fs::perm_options::replace, ec);
    CHECK(ensure_executable(exe));
    const fs::perms p644 = fs::status(exe, ec).permissions();
    CHECK((p644 & fs::perms::group_exec) != fs::perms::none);
    CHECK((p644 & fs::perms::others_exec) != fs::perms::none);
#else
    CHECK(ensure_executable(exe));
#endif
}

TEST_CASE("bundled runtime payload path helpers and bitwise-NOT unpacking") {
    CHECK(bundled_cli_relative_path("macos-universal") == fs::path("cli") / "macos-universal" / "xo");
    CHECK(bundled_cli_relative_path("linux-x86_64") == fs::path("cli") / "linux-x86_64" / "xo");
    CHECK(bundled_cli_relative_path("linux-arm64") == fs::path("cli") / "linux-arm64" / "xo");
    CHECK(bundled_cli_relative_path("windows-x86_64") == fs::path("cli") / "windows-x86_64" / "xo.exe");
    CHECK(bundled_cli_relative_path("windows-arm64") == fs::path("cli") / "windows-arm64" / "xo.exe");
    CHECK(bundled_cli_relative_path("").empty());
    CHECK(bundled_cli_relative_path("freebsd-x86_64").empty());

    CHECK(bundled_runtime_payload_relative_path("linux-x86_64") == fs::path("bin") / "libruntime.linux-x86_64.so");
    CHECK(bundled_runtime_payload_relative_path("linux-arm64") == fs::path("bin") / "libruntime.linux-arm64.so");
    CHECK(bundled_runtime_payload_relative_path("windows-x86_64") == fs::path("bin") / "libruntime.windows-x86_64.dll");
    CHECK(bundled_runtime_payload_relative_path("windows-arm64") == fs::path("bin") / "libruntime.windows-arm64.dll");
    CHECK(bundled_runtime_payload_relative_path("macos-universal").empty());
    CHECK(bundled_runtime_payload_relative_path("").empty());

    auto invert_bytes = [](const std::string &in) {
        std::string out = in;
        for (char &c : out)
            c = static_cast<char>(~static_cast<unsigned char>(c));
        return out;
    };

    TempDir tmp;
    const fs::path addon = tmp.path / "addons" / "xo";

    // Build a multi-chunk payload (> 64 KiB) containing all 256 byte values.
    std::string original;
    original.resize(150000);
    for (size_t i = 0; i < original.size(); ++i)
        original[i] = static_cast<char>(i & 0xFFu);
    const std::string obf_linux = invert_bytes(original);
    const std::string orig_win = "MZ\x90\x00windows-binary-v1";
    const std::string obf_win = invert_bytes(orig_win);

    write(addon / "bin" / "libruntime.linux-x86_64.so", obf_linux);
    write(addon / "bin" / "libruntime.windows-x86_64.dll", obf_win);

    // Unpacking linux-x86_64 creates cli/.gdignore and cli/linux-x86_64/xo,
    // keeps bin/libruntime.* intact, and does NOT unpack windows-x86_64.
    std::string err;
    auto linux_cli = unpack_bundled_cli_for_platform(addon, "linux-x86_64", &err);
    REQUIRE(linux_cli.has_value());
    CHECK(err.empty());
    CHECK(*linux_cli == addon / "cli" / "linux-x86_64" / "xo");
    CHECK(fs::is_regular_file(addon / "cli" / ".gdignore"));
    CHECK(fs::is_regular_file(addon / "bin" / "libruntime.linux-x86_64.so"));
    CHECK(!fs::exists(addon / "cli" / "windows-x86_64" / "xo.exe"));
    CHECK(read(*linux_cli) == original);
    CHECK(matches_inverted_file(addon / "bin" / "libruntime.linux-x86_64.so", *linux_cli));
    CHECK(is_executable(*linux_cli));

    // Re-running when already up to date is a no-op and succeeds.
    auto linux_cli_again = unpack_bundled_cli_for_platform(addon, "linux-x86_64", &err);
    REQUIRE(linux_cli_again.has_value());
    CHECK(err.empty());
    CHECK(read(*linux_cli_again) == original);

    // Updating the payload (same size with one flipped byte, then different size)
    // causes re-unpacking to overwrite cli/linux-x86_64/xo.
    std::string updated_same_size = original;
    updated_same_size[70000] = static_cast<char>(updated_same_size[70000] ^ 0x55);
    write(addon / "bin" / "libruntime.linux-x86_64.so", invert_bytes(updated_same_size));
    CHECK(!matches_inverted_file(addon / "bin" / "libruntime.linux-x86_64.so", *linux_cli));
    auto linux_updated = unpack_bundled_cli_for_platform(addon, "linux-x86_64", &err);
    REQUIRE(linux_updated.has_value());
    CHECK(err.empty());
    CHECK(read(*linux_updated) == updated_same_size);

    const std::string updated_smaller = "#!/bin/sh\necho v2\n";
    write(addon / "bin" / "libruntime.linux-x86_64.so", invert_bytes(updated_smaller));
    auto linux_smaller = unpack_bundled_cli_for_platform(addon, "linux-x86_64", &err);
    REQUIRE(linux_smaller.has_value());
    CHECK(err.empty());
    CHECK(read(*linux_smaller) == updated_smaller);

    // Unpacking windows-x86_64 reverses libruntime.windows-x86_64.dll into cli/windows-x86_64/xo.exe.
    auto win_cli = unpack_bundled_cli_for_platform(addon, "windows-x86_64", &err);
    REQUIRE(win_cli.has_value());
    CHECK(err.empty());
    CHECK(*win_cli == addon / "cli" / "windows-x86_64" / "xo.exe");
    CHECK(read(*win_cli) == orig_win);
    CHECK(matches_inverted_file(addon / "bin" / "libruntime.windows-x86_64.dll", *win_cli));

    // macOS has no libruntime payload; it uses cli/macos-universal/xo directly.
    CHECK(!unpack_bundled_cli_for_platform(addon, "macos-universal", &err).has_value());
    write(addon / "cli" / "macos-universal" / "xo", "#!/bin/sh\n");
    auto mac_cli = unpack_bundled_cli_for_platform(addon, "macos-universal", &err);
    REQUIRE(mac_cli.has_value());
    CHECK(*mac_cli == addon / "cli" / "macos-universal" / "xo");
    CHECK(is_executable(*mac_cli));
}

TEST_CASE("interface cli vs mcp renders conditional sections and prunes cli-only references") {
    const std::string md = "Shared.\n"
                           "<!--xo-cli-only-->\n"
                           "Run {{xo}} scene tree.\n"
                           "<!--/xo-cli-only-->\n"
                           "<!--xo-mcp-only-->\n"
                           "Call xo_search then xo_inspect.\n"
                           "<!--/xo-mcp-only-->\n";

    const std::string cli = render_markdown(md, "xo", "1.0", false, Interface::Cli);
    CHECK(cli.find("Shared.") != std::string::npos);
    CHECK(cli.find("Run xo scene tree.") != std::string::npos);
    CHECK(cli.find("xo_search") == std::string::npos);
    CHECK(cli.find("<!--") == std::string::npos);

    const std::string mcp = render_markdown(md, "xo", "1.0", false, Interface::Mcp);
    CHECK(mcp.find("Shared.") != std::string::npos);
    CHECK(mcp.find("Call xo_search then xo_inspect.") != std::string::npos);
    CHECK(mcp.find("Run xo scene tree.") == std::string::npos);
    CHECK(mcp.find("<!--") == std::string::npos);

    FileMap src = {
        {"SKILL.md", md},
        {"references/core-principles.md", "Core."},
        {"references/xo-nodes-and-scripts.md", "CLI ref."},
        {"references/xo-mcp-codemode.md", "MCP ref using {{xo}}."},
    };
    FileMap cli_tree = render_skill(src, "xo", "1.0", false, Interface::Cli);
    CHECK(cli_tree.count("references/core-principles.md") == 1);
    CHECK(cli_tree.count("references/xo-nodes-and-scripts.md") == 1);
    CHECK(cli_tree.count("references/xo-mcp-codemode.md") == 0);

    FileMap mcp_tree = render_skill(src, "xo", "1.0", false, Interface::Mcp);
    CHECK(mcp_tree.count("references/core-principles.md") == 1);
    CHECK(mcp_tree.count("references/xo-nodes-and-scripts.md") == 0);
    CHECK(mcp_tree.count("references/xo-mcp-codemode.md") == 1);
    CHECK(mcp_tree.at("references/xo-mcp-codemode.md") == "MCP ref using xo.");

    // Install CLI then switch cleanly to MCP without needing --force.
    Fixture f;
    write(f.ctx.source_dir / "SKILL.md", md);
    write(f.ctx.source_dir / "references" / "core-principles.md", "Core.");
    write(f.ctx.source_dir / "references" / "xo-editor-and-scenes.md", "CLI ref.");
    write(f.ctx.source_dir / "references" / "xo-mcp-codemode.md", "MCP ref.");

    f.ctx.desired_interface = Interface::Cli;
    auto r1 = install(f.ctx, f.claude(), Scope::Project);
    CHECK(r1.status == Status::Current);
    CHECK(r1.installed_interface == Interface::Cli);
    CHECK(fs::is_regular_file(f.dir / "references" / "xo-editor-and-scenes.md"));
    CHECK(!fs::exists(f.dir / "references" / "xo-mcp-codemode.md"));

    f.ctx.desired_interface = Interface::Mcp;
    auto p = probe(f.ctx, f.claude(), Scope::Project);
    CHECK(p.status == Status::Outdated);
    CHECK(!install_needs_force(p.status));

    auto r2 = install(f.ctx, f.claude(), Scope::Project);
    CHECK(r2.status == Status::Current);
    CHECK(r2.installed_interface == Interface::Mcp);
    CHECK(fs::is_regular_file(f.dir / "references" / "core-principles.md"));
    CHECK(fs::is_regular_file(f.dir / "references" / "xo-mcp-codemode.md"));
    CHECK(!fs::exists(f.dir / "references" / "xo-editor-and-scenes.md"));

    // Probing without an explicit desired_interface (skill list, doctor, editor dialog)
    // must treat the installed MCP skill as Current, and an update must keep it MCP.
    f.ctx.desired_interface = std::nullopt;
    auto p_default = probe(f.ctx, f.claude(), Scope::Project);
    CHECK(p_default.status == Status::Current);
    CHECK(p_default.installed_interface == Interface::Mcp);

    f.ctx.version = "0.3.0";
    CHECK(probe(f.ctx, f.claude(), Scope::Project).status == Status::Outdated);
    auto r3 = install(f.ctx, f.claude(), Scope::Project);
    CHECK(r3.status == Status::Current);
    CHECK(r3.installed_interface == Interface::Mcp);
    CHECK(!fs::exists(f.dir / "references" / "xo-editor-and-scenes.md"));
}

TEST_CASE("skill_dir honors agent env overrides and allowed_write_roots includes them") {
    Fixture f;
    TempDir xdg, claude_cfg, codex_h, hermes_h, pi_dir, dsh_h;
    f.ctx.xdg_config_home = xdg.path;
    f.ctx.claude_config_dir = claude_cfg.path;
    f.ctx.codex_home = codex_h.path;
    f.ctx.hermes_home = hermes_h.path;
    f.ctx.pi_agent_dir = pi_dir.path;
    f.ctx.dsh_home = dsh_h.path;

    const auto &opencode = *find_agent("opencode");
    const auto &claude = *find_agent("claude");
    const auto &codex = *find_agent("codex");
    const auto &hermes = *find_agent("hermes");
    const auto &pi = *find_agent("pi");
    const auto &dsh = *find_agent("dsh");

    CHECK(probe(f.ctx, opencode, Scope::Global).directory == xdg.path / "opencode" / "skills" / "godot-xo");
    CHECK(probe(f.ctx, claude, Scope::Global).directory == claude_cfg.path / "skills" / "godot-xo");
    // Codex global skills follow the Agent Skills standard (~/.agents/skills); CODEX_HOME overrides config.toml.
    CHECK(probe(f.ctx, codex, Scope::Global).directory == f.ctx.home / ".agents" / "skills" / "godot-xo");
    CHECK(probe(f.ctx, hermes, Scope::Global).directory == hermes_h.path / "skills" / "godot-xo");
    CHECK(probe(f.ctx, pi, Scope::Global).directory == pi_dir.path / "skills" / "godot-xo");
    CHECK(probe(f.ctx, dsh, Scope::Global).directory == dsh_h.path / "skills" / "godot-xo");

    // Installing OpenCode global skill into XDG_CONFIG_HOME outside $HOME succeeds (not refused by allowed-roots guard!).
    auto res = install(f.ctx, opencode, Scope::Global);
    CHECK(res.status == Status::Current);
    CHECK(fs::is_regular_file(xdg.path / "opencode" / "skills" / "godot-xo" / "SKILL.md"));

    // All 11 agents have MCP metadata populated.
    CHECK(agents().size() == 11);
    for (const auto &a : agents()) {
        CHECK(a.mcp_mode != McpMode::Unsupported);
    }

    // Relative override paths in Context are excluded from allowed_write_roots.
    Context rel = f.ctx;
    rel.opencode_config = fs::path("opencode.json");
    rel.xdg_config_home = fs::path("relative/xdg");
    for (const auto &root : allowed_write_roots(rel)) {
        CHECK(!root.empty());
        CHECK(root.is_absolute());
        CHECK(root != root.root_path());
    }

    // Un-manifested modified folder resolves to Interface::Mcp in both preflight and install(),
    // reports "unknown" as its display interface, and is NOT classified as a known MCP install
    // (so remove/switch never deletes user MCP entries).
    Fixture f2;
    CHECK(std::string(installed_interface_label(probe(f2.ctx, f2.claude(), Scope::Project))) == "");
    write(f2.dir / "SKILL.md", "user custom skill without manifest");
    const auto probed_unman = probe(f2.ctx, f2.claude(), Scope::Project);
    CHECK(probed_unman.status == Status::Modified);
    CHECK(!probed_unman.has_manifest);
    CHECK(!has_known_interface(probed_unman));
    CHECK(std::string(installed_interface_label(probed_unman)) == "unknown");
    CHECK(!is_known_mcp_install(probed_unman));
    CHECK(effective_install_interface(f2.ctx, probed_unman) == Interface::Mcp);
    const auto installed_unman = install(f2.ctx, f2.claude(), Scope::Project);
    CHECK(installed_unman.installed_interface == Interface::Mcp);
    CHECK(installed_unman.has_manifest);
    CHECK(std::string(installed_interface_label(installed_unman)) == "mcp");
    CHECK(is_known_mcp_install(installed_unman));

    // A CLI install is not a known MCP install.
    Context cli_ctx = f2.ctx;
    cli_ctx.desired_interface = Interface::Cli;
    const auto installed_cli = install(cli_ctx, f2.claude(), Scope::Project);
    CHECK(std::string(installed_interface_label(installed_cli)) == "cli");
    CHECK(!is_known_mcp_install(installed_cli));

    // HOME set to filesystem root is refused with a clear error message.
    Context root_home = f.ctx;
    root_home.claude_config_dir.reset();
    root_home.home = f.tmp.path.root_path();
    try {
        install(root_home, f.claude(), Scope::Global);
        FAIL("expected SkillError when HOME is filesystem root");
    } catch (const SkillError &e) {
        CHECK(std::string(e.what()).find("filesystem root") != std::string::npos);
    }
}

TEST_CASE("dsh project skill reports when DSH would read a different Git root") {
    Fixture f;
    const Agent &dsh = *find_agent("dsh");

    // DSH reads <git-root>/.dsh/skills. The Godot project below the Git root
    // would be invisible, so probe carries a warning for `skill list`.
    fs::create_directories(f.tmp.path / ".git");
    const auto below = probe(f.ctx, dsh, Scope::Project);
    CHECK(below.status == Status::NotInstalled);
    CHECK(below.discovery_note.find(path_string(f.tmp.path / ".dsh" / "skills")) != std::string::npos);
    CHECK(below.discovery_note.find("--scope global") != std::string::npos);
    CHECK(probe(f.ctx, dsh, Scope::Global).discovery_note.empty());

    // When the Godot project is the Git root, DSH reads the installed folder.
    fs::remove_all(f.tmp.path / ".git");
    fs::create_directories(*f.ctx.project_root / ".git");
    CHECK(probe(f.ctx, dsh, Scope::Project).discovery_note.empty());
}
