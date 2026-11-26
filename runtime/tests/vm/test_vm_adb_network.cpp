// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-vm-adb-network (unit, macOS): adb on the network through the C
// API of libvan_vm (van/vm.h, van_vm_adb_network_*) without a run: a bad
// size, version, port or flag refused; a start on the loopback at a port
// the test picked, its info (address, port, listening), a second start
// replacing the first (its port free again); a connection while no run is
// in progress refused ("Android is not running" in its log), and without
// VAN_VM_ADB_NETWORK_THIS_HOST refused as this host's own address; a bad
// trusted key refused at the start and by set_trusted() (nothing changed;
// VAN_VM_ADB_NETWORK_E_KEYS), a taken port (E_PORTS) and an address not
// this host's (E_ADDRESS) at the start; an answer to no question refused;
// no computers in (van_vm_adb_network_connections(), a bad entry size
// refused) and a disconnect of none refused; stop() (info: not listening,
// the port free) and van_vm_destroy() stopping a listener that runs.
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "van/vm.h"

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::fprintf(stderr, "%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) g_failures++;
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

// A connection to the port is closed by the listener within 2 s
bool refused(uint16_t port)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        ::close(fd);
        return true;
    }
    pollfd p{fd, POLLIN, 0};
    bool closed = false;
    if (::poll(&p, 1, 2000) > 0) {
        char c;
        closed = ::recv(fd, &c, 1, 0) <= 0;
    }
    ::close(fd);
    return closed;
}

// Nothing listens on the port: it binds with SO_REUSEADDR, as the
// listener does (a closed connection's TIME_WAIT does not count)
bool bindable(uint16_t port)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool ok = ::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0 && ::listen(fd, 1) == 0;
    ::close(fd);
    return ok;
}

struct Log {
    std::mutex mu;
    std::vector<std::string> lines;
    bool has(const std::string& part)
    {
        std::lock_guard lock(mu);
        for (const auto& l : lines) {
            if (l.find(part) != std::string::npos) return true;
        }
        return false;
    }
    // The listener closes a refused connection before it counts and logs
    // it: a line seen within 2 s
    bool has_within(const std::string& part)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!has(part)) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    }
};

void on_log(void* opaque, const char* line)
{
    auto* log = static_cast<Log*>(opaque);
    std::lock_guard lock(log->mu);
    log->lines.emplace_back(line);
    std::fprintf(stderr, "  %s\n", line);
}

van_vm_adb_network options(Log& log, uint32_t port, uint32_t flags)
{
    van_vm_adb_network o{};
    o.size = sizeof(o);
    o.version = VAN_VM_ADB_NETWORK_VERSION;
    o.flags = flags;
    o.address = "127.0.0.1";
    o.port = port;
    o.opaque = &log;
    o.log = on_log;
    return o;
}

bool info_of(van_vm* vm, van_vm_adb_network_info* i)
{
    std::memset(i, 0, sizeof(*i));
    i->size = sizeof(*i);
    return van_vm_adb_network_get_info(vm, i) == 0;
}

}  // namespace

int main()
{
    van_vm_options vo{};
    vo.size = sizeof(vo);
    vo.kernel = "/nonexistent/kernel";
    vo.instance = "/nonexistent/instance";
    vo.logs = "/nonexistent/logs";
    van_vm* vm = nullptr;
    char error[256] = {};
    if (van_vm_create(&vo, nullptr, &vm, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "van_vm_create: %s\n", error);
        return 1;
    }
    Log log;
    van_vm_adb_network_info info{};
    check(info_of(vm, &info) && info.listening == 0, "no listener at first");
    van_vm_adb_network_info small{};
    small.size = 8;
    check(van_vm_adb_network_get_info(vm, &small) == -1, "a small info refused");

    // bad options
    van_vm_adb_network o = options(log, free_port(), VAN_VM_ADB_NETWORK_THIS_HOST);
    o.size = 8;
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == -1 && *error, "a bad size refused");
    o = options(log, free_port(), VAN_VM_ADB_NETWORK_THIS_HOST);
    o.version = VAN_VM_ADB_NETWORK_VERSION + 1;
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == -1, "a later version refused");
    o = options(log, 70000, 0);
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == -1, "a bad port refused");
    o = options(log, free_port(), 0x80);
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == -1, "an unknown flag refused");
    const char* bad_keys[] = {"not a key", nullptr};
    o = options(log, free_port(), VAN_VM_ADB_NETWORK_THIS_HOST);
    o.trusted_keys = bad_keys;
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == VAN_VM_ADB_NETWORK_E_KEYS &&
              std::strstr(error, "trusted key"),
          "a bad trusted key refused at the start (E_KEYS)");
    check(info_of(vm, &info) && info.listening == 0, "nothing started by a refused start");
    {
        // a port another socket holds
        const int held = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(held, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
        ::listen(held, 1);
        socklen_t len = sizeof(sa);
        ::getsockname(held, reinterpret_cast<sockaddr*>(&sa), &len);
        o = options(log, ntohs(sa.sin_port), VAN_VM_ADB_NETWORK_THIS_HOST);
        check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == VAN_VM_ADB_NETWORK_E_PORTS,
              "a taken port refused (E_PORTS)");
        ::close(held);
    }
    o = options(log, free_port(), VAN_VM_ADB_NETWORK_THIS_HOST);
    o.address = "192.0.2.1";  // TEST-NET-1: not this host's
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == VAN_VM_ADB_NETWORK_E_ADDRESS,
          "an address not this host's refused (E_ADDRESS)");

    // a start, its info, a connection without a run
    const uint16_t port = free_port();
    o = options(log, port, VAN_VM_ADB_NETWORK_THIS_HOST);
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == 0, "started");
    check(info_of(vm, &info) && info.listening == 1 && info.port == port &&
              std::strcmp(info.address, "127.0.0.1") == 0,
          "its info: listening on 127.0.0.1 at the port asked");
    check(!bindable(port), "its port taken while it listens");
    check(refused(port), "a connection without a run: closed");
    check(log.has_within("Android is not running"), "refused: Android is not running");
    check(info_of(vm, &info) && info.refused >= 1 && info.accepted == 0, "counted as refused");
    check(van_vm_adb_network_set_trusted(vm, bad_keys, error, sizeof(error)) == VAN_VM_ADB_NETWORK_E_KEYS,
          "set_trusted: a bad key refused (E_KEYS)");
    const char* none[] = {nullptr};
    check(van_vm_adb_network_set_trusted(vm, none, error, sizeof(error)) == 0, "set_trusted: none");
    check(van_vm_adb_network_answer(vm, 1, VAN_VM_ADB_ALLOW_ONCE) == -1, "an answer to no question refused");
    check(van_vm_adb_network_answer(vm, 1, 7) == -1, "a bad answer refused");
    van_vm_adb_connection in[4];
    check(van_vm_adb_network_connections(vm, in, 4, sizeof(in[0])) == 0, "no computers in");
    check(van_vm_adb_network_connections(vm, in, 4, 8) == -1, "a bad entry size refused");
    check(van_vm_adb_network_connections(vm, nullptr, 0, sizeof(in[0])) == 0, "their count alone");
    check(van_vm_adb_network_disconnect(vm, 1) == -1, "a disconnect of none refused");

    // a second start replaces it: its port free again
    const uint16_t port2 = free_port();
    o = options(log, port2, 0);
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == 0, "started again");
    check(info_of(vm, &info) && info.port == port2, "the second's port");
    check(bindable(port), "the first's port free");
    check(refused(port2), "this host's connection: closed");
    check(log.has_within("this host's own address"), "refused as this host's own address");

    van_vm_adb_network_stop(vm);
    check(info_of(vm, &info) && info.listening == 0, "stopped: not listening");
    check(bindable(port2), "stopped: its port free");
    check(van_vm_adb_network_set_trusted(vm, none, error, sizeof(error)) == VAN_VM_ADB_NETWORK_E_OTHER,
          "set_trusted without a listener");
    check(van_vm_adb_network_connections(vm, nullptr, 0, sizeof(van_vm_adb_connection)) == 0,
          "no computers without a listener");
    van_vm_adb_network_stop(vm);

    // destroy stops one that runs
    const uint16_t port3 = free_port();
    o = options(log, port3, VAN_VM_ADB_NETWORK_THIS_HOST);
    check(van_vm_adb_network_start(vm, &o, error, sizeof(error)) == 0, "started for the destroy");
    van_vm_destroy(vm);
    check(bindable(port3), "destroyed: its port free");
    std::fprintf(stderr, "%d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
