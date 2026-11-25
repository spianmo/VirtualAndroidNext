// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-adb-network-adb (integration, macOS with Android's platform
// tools): adb on the network (src/adb_network.h) against Google's adb, on
// a private adb server of its own (another port, its user key in a
// temporary home's .android, a second key as ADB_VENDOR_KEYS), in front of a fake
// adbd (tests/adb_network_support.h): `adb connect` of an unknown user key
// asks once (its key that of adbkey.pub), allowed once it is in and `adb
// shell getprop ro.build.version.sdk` answers 37; asked again the next
// time; allowed always it is in, and in again without a question; the
// vendor key trusted lets it in without a question; denied, `adb devices`
// shows it unauthorized and it never reaches adbd.
//
//   van-runtime-test-adb-network-adb <adb>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "adb_network.h"
#include "adb_network_support.h"

extern char** environ;

namespace an = van::runtime::adbnet;
using namespace std::chrono_literals;

namespace {

std::string g_adb;
std::string g_dir;
uint16_t g_server_port = 0;
int g_failures = 0;

void check(bool ok, const std::string& what)
{
    std::fprintf(stderr, "%s: %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) g_failures++;
}

// Runs a command with the test's environment for adb, its output in a
// file (adb's server, which it may start, keeps the descriptors), killed
// at the deadline; its output, or "" when it did not end in time
std::string run(std::vector<std::string> args, std::chrono::seconds timeout, int* status = nullptr)
{
    const std::string out_path = g_dir + "/out.txt";
    std::vector<std::string> env;
    for (char** e = environ; *e; e++) {
        const std::string kv = *e;
        if (kv.rfind("ANDROID_USER_HOME=", 0) == 0 || kv.rfind("ADB_VENDOR_KEYS=", 0) == 0 ||
            kv.rfind("ANDROID_ADB_SERVER_PORT=", 0) == 0 || kv.rfind("ADB_SERVER_SOCKET=", 0) == 0 ||
            kv.rfind("HOME=", 0) == 0)
            continue;
        env.push_back(kv);
    }
    env.push_back("HOME=" + g_dir);
    env.push_back("ANDROID_USER_HOME=" + g_dir + "/.android");
    env.push_back("ADB_VENDOR_KEYS=" + g_dir + "/vendor/adbkey");
    env.push_back("ADB_MDNS=0");
    std::vector<char*> argv, envp;
    args.insert(args.begin(), g_adb);
    if (g_server_port) {
        args.insert(args.begin() + 1, "-P");
        args.insert(args.begin() + 2, std::to_string(g_server_port));
    }
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, argv[0], &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return "";
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    int st = 0;
    bool ended = false;
    while (std::chrono::steady_clock::now() < deadline) {
        if (waitpid(pid, &st, WNOHANG) == pid) {
            ended = true;
            break;
        }
        std::this_thread::sleep_for(20ms);
    }
    if (!ended) {
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
    }
    std::ifstream in(out_path);
    std::stringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    std::fprintf(stderr, "  $ adb");
    for (size_t i = 1; i < args.size(); i++) std::fprintf(stderr, " %s", args[i].c_str());
    std::fprintf(stderr, "%s\n    %s\n", ended ? "" : "  (timed out)", text.c_str());
    if (status) *status = ended && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return ended ? text : "";
}

std::string first_word(const std::string& path)
{
    std::ifstream in(path);
    std::string w;
    in >> w;
    return w;
}

uint16_t free_port()
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
    socklen_t len = sizeof(sa);
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len);
    ::close(fd);
    return ntohs(sa.sin_port);
}

struct Listening {
    std::unique_ptr<an::Listener> listener;
    std::mutex mu;
    std::vector<an::KeyRequest> requests;
    std::vector<an::RequestEnd> ends;
    an::Answer answer = an::Answer::Deny;

    Listening(uint16_t upstream, std::vector<std::string> trusted)
    {
        an::Listener::Options o;
        o.address = "127.0.0.1";
        o.first_port = 0;
        o.refuse_this_host = false;
        o.trusted_keys = std::move(trusted);
        o.upstream_port = [upstream] { return upstream; };
        o.hold_timeout = 30s;
        o.key_request = [this](const an::KeyRequest& r) {
            an::Answer a;
            {
                std::lock_guard lock(mu);
                requests.push_back(r);
                a = answer;
            }
            listener->answer(r.id, a);
        };
        o.request_ended = [this](uint64_t, an::RequestEnd e) {
            std::lock_guard lock(mu);
            ends.push_back(e);
        };
        o.log = [](const std::string& line) { std::fprintf(stderr, "  %s\n", line.c_str()); };
        std::string why;
        listener = an::Listener::start(o, &why);
        if (!listener) std::fprintf(stderr, "listener: %s\n", why.c_str());
    }
    std::string target() const { return "127.0.0.1:" + std::to_string(listener->info().port); }
    size_t asked()
    {
        std::lock_guard lock(mu);
        return requests.size();
    }
};

// adb connect, then the device online and getprop through it. A key that
// is asked about makes adb connect say "failed to authenticate" at once
// (adb shows it unauthorized while the user decides, as with a phone); the
// device comes online once it is allowed.
bool connect_and_getprop(const std::string& target)
{
    const std::string out = run({"connect", target}, 30s);
    if (out.find("connected to " + target) == std::string::npos &&
        out.find("failed to authenticate to " + target) == std::string::npos)
        return false;
    int status = -1;
    run({"-s", target, "wait-for-device"}, 20s, &status);
    if (status != 0) return false;
    const std::string sdk = run({"-s", target, "shell", "getprop", "ro.build.version.sdk"}, 20s);
    return sdk.find("37") != std::string::npos;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <adb>\n", argv[0]);
        return 2;
    }
    g_adb = argv[1];
    const std::string base = (std::filesystem::temp_directory_path() / "van-adb-network-XXXXXX").string();
    std::vector<char> buf(base.begin(), base.end());
    buf.push_back('\0');
    if (!::mkdtemp(buf.data())) return 1;
    g_dir = buf.data();
    ::mkdir((g_dir + "/.android").c_str(), 0700);
    ::mkdir((g_dir + "/vendor").c_str(), 0700);

    adb_test::FakeAdbd adbd;
    run({"keygen", g_dir + "/.android/adbkey"}, 30s);
    run({"keygen", g_dir + "/vendor/adbkey"}, 30s);
    const std::string user_key = first_word(g_dir + "/.android/adbkey.pub");
    const std::string vendor_key = first_word(g_dir + "/vendor/adbkey.pub");
    check(user_key.size() == 700 && vendor_key.size() == 700, "adb keygen wrote two adbkey.pub");
    an::PublicKey parsed;
    std::string why;
    check(an::parse_public_key(user_key, &parsed, nullptr, &why), "adb's own key parses: " + why);

    g_server_port = free_port();
    run({"start-server"}, 30s);

    {
        // an unknown key: asked, allowed once; asked again the next time
        Listening l(adbd.port(), {});
        l.answer = an::Answer::AllowOnce;
        check(connect_and_getprop(l.target()), "allowed once: adb shell getprop answers 37");
        check(l.asked() == 1, "asked once");
        {
            std::lock_guard lock(l.mu);
            check(!l.requests.empty() && l.requests[0].key == user_key, "the key asked about is adbkey.pub's");
        }
        run({"disconnect", l.target()}, 20s);
        check(connect_and_getprop(l.target()), "allowed once again");
        check(l.asked() == 2, "asked again");
        run({"disconnect", l.target()}, 20s);
    }
    {
        // allowed always: in again without a question
        Listening l(adbd.port(), {});
        l.answer = an::Answer::AllowAlways;
        check(connect_and_getprop(l.target()), "allowed always: adb shell getprop answers 37");
        run({"disconnect", l.target()}, 20s);
        l.answer = an::Answer::Deny;
        check(connect_and_getprop(l.target()), "in again");
        check(l.asked() == 1, "not asked again");
        run({"disconnect", l.target()}, 20s);
    }
    {
        // the vendor key trusted: in without a question
        Listening l(adbd.port(), {vendor_key + " vendor@test"});
        check(connect_and_getprop(l.target()), "a trusted key: adb shell getprop answers 37");
        check(l.asked() == 0, "not asked");
        run({"disconnect", l.target()}, 20s);
    }
    {
        // denied: unauthorized, never at adbd
        const unsigned before = adbd.connections();
        Listening l(adbd.port(), {});
        l.answer = an::Answer::Deny;
        run({"connect", l.target()}, 30s);
        bool unauthorized = false;
        for (int i = 0; i < 20 && !unauthorized; i++) {
            const std::string devices = run({"devices"}, 20s);
            unauthorized = devices.find(l.target() + "\tunauthorized") != std::string::npos;
            if (!unauthorized) std::this_thread::sleep_for(250ms);
        }
        check(unauthorized, "denied: adb devices shows it unauthorized");
        check(adbd.connections() == before, "denied: it never reached adbd");
        std::lock_guard lock(l.mu);
        check(!l.ends.empty() && l.ends[0] == an::RequestEnd::Denied, "denied: the request ended denied");
        run({"disconnect", l.target()}, 20s);
    }
    run({"kill-server"}, 20s);
    std::error_code ec;
    std::filesystem::remove_all(g_dir, ec);
    std::fprintf(stderr, "%d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
