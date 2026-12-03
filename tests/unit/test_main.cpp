#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "framing.hpp"
#include "paths.hpp"
#include "registry.hpp"
#include "rpc_client.hpp"
#include "xo_server.hpp"

namespace fs = std::filesystem;
using namespace xo;

namespace {

/// Points the registry at a fresh private directory for one test.
struct TempRuntimeDir {
    fs::path dir;
    TempRuntimeDir() {
        dir = fs::temp_directory_path() / ("xo-test-" + std::to_string(registry::current_pid()) + "-" +
                                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
#ifdef _WIN32
        _putenv_s("XO_RUNTIME_DIR", path_string(dir).c_str());
#else
        setenv("XO_RUNTIME_DIR", path_string(dir).c_str(), 1);
#endif
    }
    ~TempRuntimeDir() {
        std::error_code ec;
        fs::remove_all(dir, ec);
#ifdef _WIN32
        _putenv_s("XO_RUNTIME_DIR", "");
#else
        unsetenv("XO_RUNTIME_DIR");
#endif
    }
};

/// Runs the main-thread side of a server: answers echo and ping.
void serve_until(XoServer &server, const std::atomic<bool> &done) {
    while (!done) {
        IncomingRequest r;
        while (server.pop(r)) {
            if (r.method == "echo")
                server.send(r.connection, make_result(r.id, r.params));
            else
                server.send(r.connection, make_error(r.id, err::MethodNotFound, "unknown method"));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

} // namespace

TEST_CASE("frames round-trip, including split and joined frames") {
    const std::string a = encode_frame("{\"a\":1}");
    const std::string b = encode_frame("");
    const std::string c = encode_frame(std::string(70000, 'x'));
    const std::string all = a + b + c;

    FrameReader reader;
    for (std::size_t i = 0; i < all.size(); i += 7)
        reader.feed(all.data() + i, std::min<std::size_t>(7, all.size() - i));
    auto f1 = reader.next();
    auto f2 = reader.next();
    auto f3 = reader.next();
    REQUIRE(f1);
    REQUIRE(f2);
    REQUIRE(f3);
    CHECK(*f1 == "{\"a\":1}");
    CHECK(f2->empty());
    CHECK(f3->size() == 70000);
    CHECK_FALSE(reader.next());
}

TEST_CASE("an oversized frame fails the reader") {
    FrameReader reader(16);
    const std::string big = encode_frame(std::string(17, 'x'));
    reader.feed(big.data(), big.size());
    CHECK_FALSE(reader.next());
    CHECK(reader.failed());
}

TEST_CASE("a truncated frame waits for more bytes") {
    FrameReader reader;
    const std::string f = encode_frame("hello");
    reader.feed(f.data(), 6);
    CHECK_FALSE(reader.next());
    CHECK_FALSE(reader.failed());
    reader.feed(f.data() + 6, f.size() - 6);
    CHECK(reader.next().value() == "hello");
}

TEST_CASE("endpoints parse") {
    Endpoint e;
    REQUIRE(parse_endpoint("unix:/tmp/a.sock", e, nullptr));
    CHECK(e.kind == Endpoint::Kind::Unix);
    CHECK(e.path == "/tmp/a.sock");
    REQUIRE(parse_endpoint("tcp:example.com:6010", e, nullptr));
    CHECK(e.kind == Endpoint::Kind::Tcp);
    CHECK(e.host == "example.com");
    CHECK(e.port == 6010);
    REQUIRE(parse_endpoint("[::1]:7", e, nullptr));
    CHECK(e.host == "::1");
    CHECK_FALSE(parse_endpoint("nonsense", e, nullptr));
}

TEST_CASE("strip_nulls removes null members recursively") {
    json j = {{"a", nullptr}, {"b", {{"c", nullptr}, {"d", 1}}}, {"e", json::array({nullptr, 2})}};
    json s = strip_nulls(j);
    CHECK_FALSE(s.contains("a"));
    CHECK_FALSE(s["b"].contains("c"));
    CHECK(s["b"]["d"] == 1);
    CHECK(s["e"].size() == 2); // array items stay in place
}

void touch(const fs::path &file) { std::ofstream(file) << "x"; }

InstanceDescriptor descriptor_for(const std::string &name, std::int64_t pid) {
    InstanceDescriptor d;
    d.name = name;
    d.pid = pid;
    d.project_path = "/p";
    d.token = "t";
    return d;
}

TEST_CASE("registry writes, lists and prunes descriptors") {
    TempRuntimeDir tmp;
    std::string error;
    registry::NameLock lock = registry::reserve_name("", &error);
    REQUIRE(lock.held());
    const std::string name = lock.name();
    CHECK(name == "godot-1");
    // This process holds the lock, so the next free name is godot-2.
    CHECK(registry::next_free_name() == "godot-2");

    InstanceDescriptor live;
    live.name = name;
    live.pid = registry::current_pid();
    live.project_path = "/p";
    live.token = "t";
    REQUIRE(registry::write_descriptor(live, &error));

    // Nobody holds the lock of godot-9. Its pid is alive (it is ours), as after
    // the OS gives the pid of a crashed editor to a new process.
    InstanceDescriptor dead = descriptor_for("godot-9", registry::current_pid());
    REQUIRE(registry::write_descriptor(dead, &error));

    auto all = registry::list();
    REQUIRE(all.size() == 1);
    CHECK(all[0].name == name);
    CHECK_FALSE(fs::exists(registry::descriptor_path("godot-9")));
    CHECK_FALSE(fs::exists(registry::lock_path("godot-9")));

    // A held name cannot be taken, also not from the same process.
    CHECK(registry::lock_held(name));
    CHECK_FALSE(registry::reserve_name(name, &error).held());
    CHECK_FALSE(registry::prune(name));
    CHECK(registry::find(name));

    registry::remove_instance(lock);
    CHECK_FALSE(lock.held());
    CHECK_FALSE(registry::lock_held(name));
    CHECK_FALSE(fs::exists(registry::descriptor_path(name)));
    CHECK(registry::list().empty());
}

TEST_CASE("list deletes leftover files but keeps a starting instance") {
    TempRuntimeDir tmp;
    std::string error;
    // Crash before the descriptor was written.
    touch(registry::lock_path("godot-5"));
    touch(registry::socket_path("godot-6"));
    // Crash between write and rename (pid 999999 does not exist).
    const fs::path temp = registry::runtime_dir() / "godot-7.json.tmp999999";
    touch(temp);
    // A descriptor that is not valid JSON, with no owner.
    std::ofstream(registry::descriptor_path("godot-8")) << "{";
    // An editor that holds its lock but did not write its descriptor yet.
    registry::NameLock starting = registry::try_lock("godot-3");
    REQUIRE(starting.held());
    touch(registry::socket_path("godot-3"));

    CHECK(registry::list().empty());
    CHECK_FALSE(fs::exists(registry::lock_path("godot-5")));
    CHECK_FALSE(fs::exists(registry::socket_path("godot-6")));
    CHECK_FALSE(fs::exists(temp));
    CHECK_FALSE(fs::exists(registry::descriptor_path("godot-8")));
    CHECK(fs::exists(registry::lock_path("godot-3")));
    CHECK(fs::exists(registry::socket_path("godot-3")));
    CHECK(registry::next_free_name() == "godot-1");
}

TEST_CASE("remove_instance does not delete files after the lock file was replaced") {
    TempRuntimeDir tmp;
    std::string error;
    registry::NameLock old_lock = registry::reserve_name("godot-1", &error);
    REQUIRE(old_lock.held());
    CHECK(old_lock.still_owned());
#ifndef _WIN32
    // Something deletes the lock file, and a second process takes the name.
    fs::remove(registry::lock_path("godot-1"));
    CHECK_FALSE(old_lock.still_owned());
    registry::NameLock new_lock = registry::reserve_name("godot-1", &error);
    REQUIRE(new_lock.held());
    REQUIRE(registry::write_descriptor(descriptor_for("godot-1", registry::current_pid()), &error));

    registry::remove_instance(old_lock);
    CHECK(fs::exists(registry::descriptor_path("godot-1")));
    CHECK(registry::find("godot-1"));
    registry::remove_instance(new_lock);
    CHECK_FALSE(fs::exists(registry::descriptor_path("godot-1")));
#else
    // Windows does not let anybody delete a file we hold open.
    std::error_code ec;
    fs::remove(registry::lock_path("godot-1"), ec);
    CHECK(old_lock.still_owned());
    registry::remove_instance(old_lock);
#endif
}

#ifndef _WIN32
TEST_CASE("the kernel releases the lock when the owner is killed") {
    TempRuntimeDir tmp;
    int ready[2];
    REQUIRE(::pipe(ready) == 0);
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        std::string error;
        registry::NameLock lock = registry::reserve_name("", &error);
        if (!lock.held() || !registry::write_descriptor(descriptor_for(lock.name(), registry::current_pid()), &error))
            ::_exit(1);
        touch(registry::socket_path(lock.name()));
        ssize_t n = ::write(ready[1], "k", 1);
        (void)n;
        for (;;)
            ::pause();
    }
    ::close(ready[1]);
    char c = 0;
    REQUIRE(::read(ready[0], &c, 1) == 1);
    ::close(ready[0]);

    CHECK(registry::lock_held("godot-1"));
    auto live = registry::list();
    REQUIRE(live.size() == 1);
    CHECK(live[0].pid == child);
    CHECK(registry::next_free_name() == "godot-2");

    ::kill(child, SIGKILL);
    int status = 0;
    ::waitpid(child, &status, 0);

    CHECK_FALSE(registry::lock_held("godot-1"));
    CHECK(registry::list().empty());
    CHECK_FALSE(fs::exists(registry::descriptor_path("godot-1")));
    CHECK_FALSE(fs::exists(registry::socket_path("godot-1")));
    CHECK_FALSE(fs::exists(registry::lock_path("godot-1")));
    std::string error;
    CHECK(registry::reserve_name("", &error).name() == "godot-1");
}

TEST_CASE("processes that race for names over stale entries get different names") {
    TempRuntimeDir tmp;
    std::string error;
    // Stale entries from crashed editors. The pids are alive (ours), as after pid reuse.
    for (const char *name : {"godot-1", "godot-2", "godot-3"}) {
        REQUIRE(registry::write_descriptor(descriptor_for(name, registry::current_pid()), &error));
        touch(registry::lock_path(name));
        touch(registry::socket_path(name));
    }

    constexpr int kChildren = 8;
    int go[2], names[2];
    REQUIRE(::pipe(go) == 0);
    REQUIRE(::pipe(names) == 0);
    std::vector<pid_t> children;
    for (int i = 0; i < kChildren; ++i) {
        const pid_t child = ::fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            ::close(go[1]);
            ::close(names[0]);
            char c;
            // Wait for the start signal: the parent closes the pipe.
            while (::read(go[0], &c, 1) > 0) {
            }
            // Half of the children also prune while the others reserve.
            if (i % 2 == 0)
                registry::list();
            std::string err;
            registry::NameLock lock = registry::reserve_name("", &err);
            std::string line = (lock.held() ? lock.name() : "error: " + err) + "\n";
            if (lock.held() && !registry::write_descriptor(descriptor_for(lock.name(), registry::current_pid()), &err))
                line = "error: " + err + "\n";
            ssize_t n = ::write(names[1], line.data(), line.size());
            (void)n;
            // Keep the lock until the parent has checked everything.
            for (;;)
                ::pause();
        }
        children.push_back(child);
    }
    ::close(go[0]);
    ::close(names[1]);
    ::close(go[1]);

    std::string text;
    char buffer[256];
    int lines = 0;
    while (lines < kChildren) {
        const ssize_t n = ::read(names[0], buffer, sizeof buffer);
        if (n <= 0)
            break;
        text.append(buffer, static_cast<std::size_t>(n));
        lines = static_cast<int>(std::count(text.begin(), text.end(), '\n'));
    }
    ::close(names[0]);

    std::set<std::string> taken;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        CHECK_MESSAGE(line.rfind("error", 0) != 0, line);
        taken.insert(line);
    }
    CHECK(taken.size() == static_cast<std::size_t>(kChildren));
    for (int n = 1; n <= kChildren; ++n)
        CHECK(taken.count("godot-" + std::to_string(n)) == 1);
    CHECK(registry::list().size() == static_cast<std::size_t>(kChildren));

    for (pid_t child : children) {
        ::kill(child, SIGKILL);
        int status = 0;
        ::waitpid(child, &status, 0);
    }
    CHECK(registry::list().empty());
}
#endif

TEST_CASE("instance info uses the Swift key names") {
    InstanceDescriptor d;
    d.name = "godot-1";
    d.pid = 42;
    d.project_path = "/p";
    d.token = "secret";
    json info = instance_info_json(d);
    CHECK(info["processIdentifier"] == 42);
    CHECK(info["launchKind"] == "editor");
    CHECK(info["projectPath"] == "/p");
    CHECK_FALSE(info.contains("token"));
    CHECK_FALSE(info.contains("launchTarget"));
}

TEST_CASE("tokens are random and compare in constant time") {
    const std::string a = registry::generate_token();
    const std::string b = registry::generate_token();
    CHECK(a.size() == 64);
    CHECK(a != b);
    CHECK(registry::token_equals(a, a));
    CHECK_FALSE(registry::token_equals(a, b));
    CHECK_FALSE(registry::token_equals(a, a.substr(1)));
}

TEST_CASE("server and client: hello, calls, auth failure, notifications") {
    TempRuntimeDir tmp;
    net::initialize();
    XoServer server;
    XoServer::Config config;
    config.unix_path = path_string(tmp.dir / "s.sock");
    config.local_token = "good";
    config.tcp_host = "127.0.0.1";
    config.tcp_port = 0;
    config.tcp_token = "remote";
    config.topics = {"output"};
    std::string error;
    REQUIRE_MESSAGE(server.start(config, &error), error);
    server.set_hello_result({{"name", "test"}});

    std::atomic<bool> done{false};
    std::thread main_thread([&] { serve_until(server, done); });

    SUBCASE("unix socket") {
        RpcClient client;
        client.connect("unix:" + config.unix_path, "good", 5000);
        CHECK(client.hello()["name"] == "test");
        json r = client.call("echo", {{"x", 1}}, 5000);
        CHECK(r["x"] == 1);
        CHECK_THROWS_AS(client.call("nope", nullptr, 5000), RpcError);

        // Large payload (bigger than the unauthenticated limit).
        json big = {{"s", std::string(1 << 20, 'y')}};
        CHECK(client.call("echo", big, 5000)["s"].get<std::string>().size() == (1u << 20));

        // Only the configured topics can be subscribed.
        try {
            client.call("subscribe", {{"topic", "other"}}, 5000);
            FAIL("subscribe to an unknown topic should fail");
        } catch (const RpcError &e) {
            CHECK(e.code() == err::InvalidParams);
            CHECK(std::string(e.what()).find("offers: output") != std::string::npos);
        }

        // Notifications reach subscribers only.
        CHECK_FALSE(server.has_subscribers("output"));
        client.call("subscribe", {{"topic", "output"}}, 5000);
        CHECK(server.has_subscribers("output"));
        server.publish("output", {{"line", "hi"}});
        server.publish("other", {{"line", "no"}});
        json n;
        REQUIRE(client.read_notification(n, 2000));
        CHECK(n["method"] == "output");
        CHECK(n["params"]["line"] == "hi");
        CHECK_FALSE(client.read_notification(n, 200));

        client.call("unsubscribe", {{"topic", "output"}}, 5000);
        CHECK_FALSE(server.has_subscribers("output"));
    }
    SUBCASE("wrong token is rejected") {
        RpcClient client;
        try {
            client.connect("unix:" + config.unix_path, "bad", 5000);
            FAIL("connect should fail");
        } catch (const RpcError &e) {
            CHECK(e.code() == err::AuthFailed);
        }
    }
    SUBCASE("the local token does not open the TCP listener") {
        RpcClient remote;
        CHECK_THROWS_AS(remote.connect("tcp:127.0.0.1:" + std::to_string(server.tcp_port()), "good", 5000), RpcError);
        RpcClient ok;
        ok.connect("tcp:127.0.0.1:" + std::to_string(server.tcp_port()), "remote", 5000);
        CHECK(ok.call("echo", {{"y", 2}}, 5000)["y"] == 2);
    }

    done = true;
    main_thread.join();
    server.stop();
}

TEST_CASE("paths: resolve_real_path resolves symlinks and strips extended prefixes") {
    TempRuntimeDir tmp;
    const fs::path pkg_dir = tmp.dir / "pkg" / "bin";
    const fs::path links_dir = tmp.dir / "links";
    fs::create_directories(pkg_dir);
    fs::create_directories(links_dir);

    const fs::path target = pkg_dir / "xo_target";
    {
        std::ofstream out(target, std::ios::binary);
        out << "bin";
    }
    const fs::path resolved_target = resolve_real_path(target);
    CHECK(fs::equivalent(resolved_target, target));
    const std::string resolved_str = path_string(resolved_target);
    CHECK(resolved_str.rfind("\\\\?\\", 0) != 0);

    // Non-existent path falls back unchanged.
    const fs::path missing = tmp.dir / "does_not_exist";
    CHECK(resolve_real_path(missing) == missing);

    // Symlink resolution (e.g., WinGet Links\xo.exe -> Packages\...\xo.exe).
    const fs::path link = links_dir / "xo_link";
    std::error_code ec;
    fs::create_symlink(target, link, ec);
    if (!ec) {
        const fs::path resolved_link = resolve_real_path(link);
        CHECK(fs::equivalent(resolved_link, target));
        CHECK(resolved_link.parent_path() == resolved_target.parent_path());
        CHECK(path_string(resolved_link).rfind("\\\\?\\", 0) != 0);
    }
}
