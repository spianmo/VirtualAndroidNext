// SPDX-License-Identifier: GPL-2.0-or-later
//
// The option file, boot.json (both formats, and as van_images writes it)
// and the JSON reader under them; an instance's boot planned from them; the
// instance's lock, also held by van-run's kernel process.
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../src/instance.h"
#include "../src/instance_lock_spawn.h"
#include "../src/json.h"
#include "../src/kernel_cmdline.h"
#include "check.h"
#include "van/runtime/config.h"

#if VAN_RUNTIME_TEST_IMAGES
#include "van/images/prepare.hpp"
#include "van/images/snapshot.hpp"
#endif

extern char** environ;

using namespace van::runtime;

namespace {

const char* kBootV1 = R"({
  "format": 1,
  "profile": "api37.0",
  "tier": 1,
  "api_level": "37.0",
  "android": "17",
  "image": {"dir": "/img", "package": "p", "revision": 6, "store_id": "s", "license": "l"},
  "serial": "VAN000000000001",
  "ram_mib": 4096,
  "kernel_cmdline": "8250.nr_uarts=1 bootconfig",
  "initrd": null,
  "props_delivery": "bootconfig",
  "androidboot": {"androidboot.hardware": "ranchu"},
  "qemud_props": {},
  "disks": [
    {"slot": "vda", "role": "system", "path": "/img/system.img", "read_only": true, "mmio": 167786496},
    {"slot": "vdb", "role": "cache", "path": "/inst/cache.img", "read_only": false, "mmio": 167787008},
    {"slot": "vdc", "role": "userdata", "path": "/inst/userdata.img", "read_only": false, "mmio": 167787520},
    {"slot": "vdd", "role": "metadata", "path": "/inst/metadata.img", "read_only": false, "mmio": 167788032},
    {"slot": "vde", "role": "vendor", "path": "/img/vendor.img", "read_only": true, "mmio": 167788544}
  ],
  "device_tree": {"hardware": "ranchu", "fstab": {"vendor.compatible": "android,vendor", "vendor.dev": "/dev/block/vde"}},
  "transport": {"pipe": "vsock", "pipe_device": "goldfish_pipe_dprctd", "adb": "vsock", "binder": "binderfs",
                "vsock_guest_cid": 77, "vsock_host_cid": 2, "vsock_pipe_port": 5000, "vsock_refused_port": 5001,
                "adb_port": 5555},
  "kernel_features": ["binderfs", "goldfish_sync", "goldfish_address_space", "goldfish_battery",
                      "virtio_console", "virtio_input", "vsock"],
  "selinux": "enforcing"
})";

std::string boot_v2()
{
    std::string s = kBootV1;
    s.replace(s.find("\"format\": 1"), 11, "\"format\": 2");
    const std::string devices = R"("devices": {"rng": true, "net": false, "battery": true, "sync": true, "rtc": true,
      "pipe": true, "address_space": false, "vsock": true, "console": true,
      "console_ports": [{"id": 0, "name": "", "console": true}, {"id": 1, "name": "", "console": true},
                        {"id": 2, "name": "uwb", "console": true}, {"id": 3, "name": "bluetooth", "console": false}],
      "touchscreens": 2, "keyboard": false, "goldfish_events": false},
  "display": {"width": 720, "height": 1280, "density": 320, "vsync": 60},
  )";
    s.insert(s.find("\"kernel_cmdline\""), devices);
    return s;
}

}  // namespace

TEST(json_values_and_errors)
{
    json::Value v;
    std::string err;
    REQUIRE(json::parse(R"( {"a": [1, -2, 9223372036854775807, -9223372036854775808], "b": "x\u00e9\n",
                             "c": {"d": null, "e": true}} )",
                        v, &err));
    REQUIRE(v.is_object());
    CHECK_EQ(v.find("a")->items().size(), size_t{4});
    CHECK_EQ(v.find("a")->items()[1].as_int(), int64_t{-2});
    CHECK_EQ(v.find("a")->items()[3].as_int(), INT64_MIN);
    CHECK_EQ(v.find("b")->as_string(), std::string("x\xc3\xa9\n"));
    CHECK(v.find("c")->find("d")->is_null());
    CHECK(v.find("c")->find("e")->as_bool());
    for (const char* bad : {"{", "[1,]", "{\"a\":1,\"a\":2}", "1.5", "1e3", "9223372036854775808", "01",
                            "\"\\ud800\"", "nul", "{} x", "\"a\nb\""}) {
        json::Value out;
        CHECK(!json::parse(bad, out, &err));
    }
    std::string deep(65, '[');
    deep += std::string(65, ']');
    CHECK(!json::parse(deep, v, &err));
}

TEST(options_without_boot_json)
{
    Config c;
    std::string err;
    const char* text =
        "# a test board\n"
        "format = 1\n"
        "api_level = 37\n"
        "disk.vda = /work/rootfs.img\n"
        "disk.vdb.read_only = true\n"
        "console.hvc0 = stderr\n"
        "console.hvc1 = file:/work/logcat.txt\n"
        "console.uwb = append:/work/uwb.txt\n"
        "adb.forward = 127.0.0.1:5037\n"
        "log.level = debug\n"
        "extensions = test\n"
        "ext.test.x = 1\n"
        "battery.capacity = 77\n"
        "engine_profile = /work/profile\n"
        "engine_stats = true\n"
        "engine_units = /work/units.pages\n"
        "engine_units_map = state\n";
    REQUIRE(parse_config(text, nullptr, c, &err));
    CHECK_EQ(c.api_level, 37);
    CHECK_EQ(c.engine_profile, std::string("/work/profile"));
    CHECK(c.engine_stats);
    CHECK_EQ(c.engine_units, std::string("/work/units.pages"));
    CHECK_EQ(c.engine_units_map, std::string("state"));
    CHECK_EQ(c.disks[0].path, std::string("/work/rootfs.img"));
    CHECK(!c.disks[0].read_only);
    CHECK(c.disks[1].path.empty());
    CHECK(c.disks[1].read_only);
    CHECK(c.console_sinks.at("hvc0").kind == Sink::Kind::Stderr);
    CHECK_EQ(c.console_sinks.at("hvc1").path, std::string("/work/logcat.txt"));
    CHECK(c.console_sinks.at("hvc1").kind == Sink::Kind::File);
    CHECK(c.console_sinks.at("uwb").kind == Sink::Kind::Append);
    CHECK_EQ(c.console_sinks.at("uwb").path, std::string("/work/uwb.txt"));
    CHECK_EQ(c.adb_forward, std::string("127.0.0.1:5037"));
    CHECK(c.log_debug);
    CHECK_EQ(c.extensions.size(), size_t{1});
    CHECK_EQ(c.extension_options.at("test.x"), std::string("1"));
    CHECK_EQ(c.battery_capacity, 77);
    // API 37: hvc0, hvc1, uwb, bluetooth
    REQUIRE(c.console_ports.size() == 4);
    CHECK(c.console_ports[2].console && c.console_ports[2].name == "uwb");
    CHECK(!c.console_ports[3].console && c.console_ports[3].name == "bluetooth");
    CHECK(c.pipe && c.vsock && c.sync && c.address_space && c.battery && c.rtc && c.console);
}

TEST(options_errors)
{
    Config c;
    std::string err;
    CHECK(!parse_config("api_level = 37\n", nullptr, c, &err));  // no format
    CHECK(!parse_config("format = 2\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\nnope = 1\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\ndisk.vdf = x\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\nconsole.hvc0 = tty\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\nadb.forward = 5555\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\nadb.forward = 127.0.0.1:65536\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\nadb.forward = :5555\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\nadb.forward = 127.0.0.1:\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\napi_level = 1\napi_level = 2\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\njust words\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\ndevices = rng gpu\n", nullptr, c, &err));
}

TEST(options_adb_forward)
{
    Config c;
    std::string err;
    // Port 0: a free port, picked when the runtime listens.
    REQUIRE(parse_config("format = 1\nadb.forward = 127.0.0.1:0\n", nullptr, c, &err));
    CHECK_EQ(c.adb_forward, std::string("127.0.0.1:0"));
    REQUIRE(parse_config("format = 1\nadb.forward = localhost:65535\n", nullptr, c, &err));
    CHECK_EQ(c.adb_forward, std::string("localhost:65535"));
    REQUIRE(parse_config("format = 1\nadb.forward = none\n", nullptr, c, &err));
    CHECK(c.adb_forward.empty());
}

// The networks of virtio-net and of the Wi-Fi's access point, by backend name
TEST(options_network_backends)
{
    Config c;
    std::string err;
    REQUIRE(parse_config("format = 1\n", nullptr, c, &err));
    CHECK(c.net_backend.empty() && c.wifi_backend.empty());
    REQUIRE(parse_config("format = 1\nwifi.backend = slirp\n", nullptr, c, &err));
    CHECK_EQ(c.wifi_backend, std::string("slirp"));
    CHECK(c.net_backend.empty());
    REQUIRE(parse_config("format = 1\nwifi.backend = none\nnet.backend = slirp\n", nullptr, c, &err));
    CHECK(c.wifi_backend.empty());
    CHECK_EQ(c.net_backend, std::string("slirp"));
    CHECK(!parse_config("format = 1\nwifi.backend = Slirp!\n", nullptr, c, &err));
    CHECK(!parse_config("format = 1\nwifi.backend = slirp\nwifi.backend = none\n", nullptr, c, &err));
}

TEST(options_device_list)
{
    Config c;
    std::string err;
    REQUIRE(parse_config("format = 1\ndevices = rng console vsock keyboard\n", nullptr, c, &err));
    CHECK(c.rng && c.console && c.vsock && c.keyboard);
    CHECK(!c.net && !c.battery && !c.sync && !c.pipe && !c.address_space && !c.rtc);
    CHECK_EQ(c.touchscreens, 0u);
    REQUIRE(parse_config("format = 1\ndevices = none\n", nullptr, c, &err));
    CHECK(!c.console && c.console_ports.empty());
}

TEST(options_peripheral_devices_and_ports)
{
    Config c;
    std::string err;
    // Off by default: the test board, every boot.json format.
    REQUIRE(parse_config("format = 1\n", nullptr, c, &err));
    CHECK(!c.console2 && !c.sound && !c.wifi && c.console2_ports.empty());
    // The stock board's second console with its "modem" port (id 1), the
    // sound and Wi-Fi switches.
    REQUIRE(parse_config("format = 1\ndevices = vsock console console2 sound wifi\n"
                         "console2_ports = - port:modem\n",
                         nullptr, c, &err));
    CHECK(c.console && c.console2 && c.sound && c.wifi && !c.rng);
    CHECK(c.wifi_backend.empty());  // the access point off
    REQUIRE(c.console2_ports.size() == 1);
    CHECK_EQ(c.console2_ports[0].id, 1u);
    CHECK_EQ(c.console2_ports[0].name, std::string("modem"));
    CHECK(!c.console2_ports[0].console);
    CHECK_EQ(c.console_ports.size(), size_t{4});  // API 37's stock ports stay
    // console_ports replaces the stock ports (here without "uwb": port 2 unused).
    REQUIRE(parse_config("format = 1\napi_level = 37\nconsole_ports = hvc hvc - port:bluetooth\n", nullptr, c, &err));
    REQUIRE(c.console_ports.size() == 3);
    CHECK(c.console_ports[1].console && c.console_ports[1].id == 1);
    CHECK(!c.console_ports[2].console && c.console_ports[2].id == 3 && c.console_ports[2].name == "bluetooth");
    // Ports only for a device that is present.
    REQUIRE(parse_config("format = 1\ndevices = console\nconsole2_ports = - port:modem\n", nullptr, c, &err));
    CHECK(!c.console2 && c.console2_ports.empty());
    std::vector<ConsolePortSpec> ports;
    REQUIRE(parse_console_ports("hvc hvc:uwb - port:bt", ports, &err));
    REQUIRE(ports.size() == 3);
    CHECK(ports[1].console && ports[1].name == "uwb" && ports[2].id == 3);
    CHECK(parse_console_ports("", ports, &err) && ports.empty());
    for (const char* bad : {"hvc:", "port:", "port:a port:a", "tty", "port:a/b"}) {
        CHECK(!parse_console_ports(bad, ports, &err));
    }
    // The board's port rules.
    for (const char* bad : {
             "format = 1\ndevices = console console2\n",  // console2 without ports
             "format = 1\ndevices = console console2\nconsole2_ports = hvc\n",  // generic ports only
             "format = 1\ndevices = console console2\nconsole2_ports = - port:bluetooth\n",  // one name, one port
             "format = 1\nconsole_ports = hvc nope\n",
         }) {
        CHECK(!parse_config(bad, nullptr, c, &err));
    }
    REQUIRE(!parse_config("format = 1\ndevices = console console2\nconsole2_ports = - port:bluetooth\n", nullptr, c,
                          &err));
    CHECK(err.find("bluetooth") != std::string::npos);
}

TEST(boot_json_format_1)
{
    Config c;
    std::string err;
    const std::string boot = kBootV1;
    REQUIRE(parse_config("format = 1\nboot_json = /inst/boot.json\ndisk.vdc = /other.img\n", &boot, c, &err));
    CHECK_EQ(c.boot_json_format, 1);
    CHECK_EQ(c.api_level, 37);
    CHECK_EQ(c.profile, std::string("api37.0"));
    CHECK_EQ(c.disks[0].path, std::string("/img/system.img"));
    CHECK(c.disks[0].read_only);
    CHECK_EQ(c.disks[2].path, std::string("/other.img"));  // the option file wins
    CHECK_EQ(c.disks[4].path, std::string("/img/vendor.img"));
    REQUIRE(c.dt_fstab.size() == 2);
    CHECK_EQ(c.dt_fstab[0].first, std::string("vendor.compatible"));
    CHECK(c.pipe && c.vsock && c.sync && c.address_space && c.battery && c.console && c.keyboard);
    CHECK_EQ(c.touchscreens, 1u);
    CHECK_EQ(c.vsock_guest_cid, uint64_t{77});
    CHECK_EQ(c.vsock_pipe_port, 5000u);
    CHECK_EQ(c.adb_port, 5555u);
    CHECK_EQ(c.console_ports.size(), size_t{4});
}

TEST(boot_json_format_2)
{
    Config c;
    std::string err;
    const std::string boot = boot_v2();
    REQUIRE(parse_config("format = 1\nboot_json = /inst/boot.json\n", &boot, c, &err));
    CHECK_EQ(c.boot_json_format, 2);
    CHECK(c.rng && !c.net && c.pipe && !c.address_space && c.vsock && c.console && !c.keyboard);
    CHECK_EQ(c.touchscreens, 2u);
    REQUIRE(c.console_ports.size() == 4);
    CHECK_EQ(c.console_ports[3].name, std::string("bluetooth"));
    CHECK_EQ(c.display.width, 720u);
    CHECK_EQ(c.display.height, 1280u);
    CHECK_EQ(c.display.density, 320u);
    CHECK_EQ(c.display.vsync, 60u);
    CHECK_EQ(c.androidboot.at("androidboot.hardware"), std::string("ranchu"));
    CHECK(c.qemud_props.empty());
    // A boot.json without the peripheral keys (an older vanimg): all off.
    CHECK(!c.console2 && !c.sound && !c.wifi && c.console2_ports.empty());
    // With them: the second console and its ports, sound and Wi-Fi.
    std::string peripherals = boot;
    peripherals.insert(peripherals.find("\"touchscreens\""),
                       R"("console2": true, "console2_ports": [{"id": 1, "name": "modem", "console": false}],
      "sound": true, "wifi": false, )");
    REQUIRE(parse_config("format = 1\nboot_json = /inst/boot.json\n", &peripherals, c, &err));
    CHECK(c.console2 && c.sound && !c.wifi);
    REQUIRE(c.console2_ports.size() == 1);
    CHECK_EQ(c.console2_ports[0].id, 1u);
    CHECK_EQ(c.console2_ports[0].name, std::string("modem"));
    // The option file's device list wins.
    REQUIRE(parse_config("format = 1\nboot_json = /inst/boot.json\ndevices = console vsock\n", &peripherals, c,
                         &err));
    CHECK(!c.console2 && !c.sound && c.console2_ports.empty());
    std::string wrong = peripherals;
    wrong.replace(wrong.find("\"sound\": true"), 13, "\"sound\": 1   ");
    CHECK(!parse_config("format = 1\nboot_json = /inst/boot.json\n", &wrong, c, &err));
    wrong = peripherals;
    wrong.replace(wrong.find("\"modem\""), 7, "\"uwb\"  ");
    CHECK(!parse_config("format = 1\nboot_json = /inst/boot.json\n", &wrong, c, &err));
    CHECK(err.find("uwb") != std::string::npos);
    // Format 2 needs the display.
    std::string no_display = boot;
    no_display.replace(no_display.find("\"display\""), 9, "\"dsplay\"");
    CHECK(!parse_config("format = 1\nboot_json = /inst/boot.json\n", &no_display, c, &err));
}

TEST(boot_json_errors)
{
    Config c;
    std::string err;
    for (const std::string& bad : {std::string("[]"), std::string("{\"format\": 3}"),
                                   std::string(kBootV1).replace(std::string(kBootV1).find("\"vda\""), 5, "\"vdz\"")}) {
        CHECK(!parse_config("format = 1\nboot_json = /x\n", &bad, c, &err));
    }
    CHECK(!load_config("/nonexistent/vanrt.conf", c, &err));
}

#if VAN_RUNTIME_TEST_IMAGES
// boot.json as the images component writes it.
TEST(boot_json_from_van_images)
{
    van::images::BootInputs b;
    b.profile = "api37.0";
    b.tier = 1;
    b.api_level = "37.0";
    b.android = "17";
    b.serial = "VAN000000000002";
    b.ram_mib = 2048;
    b.props_delivery = "bootconfig";
    b.selinux = "permissive";
    b.dt_hardware = "ranchu";
    const char* slots[] = {"vda", "vdb", "vdc", "vdd", "vde"};
    const char* roles[] = {"system", "cache", "userdata", "metadata", "vendor"};
    for (int i = 0; i < 5; i++) {
        van::images::BootDisk d;
        d.slot = slots[i];
        d.role = roles[i];
        d.path = std::string("/inst/") + roles[i] + ".img";
        d.read_only = i == 0 || i == 4;
        d.mmio = 0xa003600 + 0x200 * static_cast<uint64_t>(i);
        b.disks.push_back(d);
    }
    b.transport.pipe_device = "goldfish_pipe_dprctd";
    b.transport.adb = "vsock";
    b.transport.binder = "binderfs";
    b.transport.vsock_guest_cid = 77;
    b.transport.vsock_host_cid = 2;
    b.transport.vsock_pipe_port = 5000;
    b.transport.vsock_refused_port = 5001;
    b.transport.adb_port = 5555;
    const std::string text = b.to_json();
    Config c;
    std::string err;
    if (!parse_config("format = 1\nboot_json = /inst/boot.json\n", &text, c, &err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        REQUIRE(false);
    }
    CHECK_EQ(c.boot_json_format, van::images::kBootJsonFormat);
    CHECK_EQ(c.api_level, 37);
    CHECK_EQ(c.disks[3].path, std::string("/inst/metadata.img"));
    CHECK(c.disks[4].read_only);
    CHECK_EQ(c.vsock_guest_cid, uint64_t{77});
    CHECK(!c.console2 && !c.sound && !c.wifi);
    // The peripheral switches and the second console's ports.
    b.devices.console = true;
    b.devices.console_ports = van::images::parse_console_ports("hvc hvc hvc:uwb port:bluetooth");
    b.devices.console2 = true;
    b.devices.console2_ports = van::images::parse_console_ports("- port:modem");
    b.devices.sound = true;
    const std::string text2 = b.to_json();
    REQUIRE(parse_config("format = 1\nboot_json = /inst/boot.json\n", &text2, c, &err));
    CHECK(c.console && c.console2 && c.sound && !c.wifi);
    REQUIRE(c.console_ports.size() == 4 && c.console2_ports.size() == 1);
    CHECK(c.console2_ports[0].id == 1 && c.console2_ports[0].name == "modem" && !c.console2_ports[0].console);
}
#endif

std::string first_word(const std::string& cmdline)
{
    const std::vector<std::string> w = cmdline_words(cmdline);
    return w.empty() ? std::string() : w[0];
}

// The kernel's command line (src/kernel_cmdline.h) as Linux's next_arg()
// splits it: whitespace outside double quotes, a word's leading quote or
// its value's, and the quote that ends the word, left out
TEST(kernel_cmdline_words)
{
    const std::vector<std::string> w =
        cmdline_words("  a=1\tvanrt=\"/x/Application Support/vanrt.conf\" \"initrd=/a b/c\"  b  \"q r\" k=\"\" e=");
    REQUIRE(w.size() == 7);
    CHECK_EQ(w[0], "a=1");
    CHECK_EQ(w[1], "vanrt=/x/Application Support/vanrt.conf");
    CHECK_EQ(w[2], "initrd=/a b/c");
    CHECK_EQ(w[3], "b");
    CHECK_EQ(w[4], "q r");
    CHECK_EQ(w[5], "k=");
    CHECK_EQ(w[6], "e=");
    // a quote inside a value stays, as next_arg() leaves it
    CHECK_EQ(first_word("x=a\"b c\"d"), "x=a\"b c\"d");
    CHECK(cmdline_words(" \t ").empty());
    // the last word of a key
    CHECK_EQ(cmdline_value("mem=1G vanrt=\"/a b/v.conf\" mem=2048M", "mem="), "2048M");
    CHECK_EQ(cmdline_value("mem=1G vanrt=\"/a b/v.conf\" mem=2048M", "vanrt="), "/a b/v.conf");
    CHECK_EQ(cmdline_value("vanrt=/v", "initrd="), "");
    // words with whitespace in quotes, read back as they were
    std::string out;
    REQUIRE(cmdline_word("vanrt=/x/Application Support/vanrt.conf", &out));
    CHECK_EQ(out, "vanrt=\"/x/Application Support/vanrt.conf\"");
    CHECK_EQ(first_word(out), "vanrt=/x/Application Support/vanrt.conf");
    REQUIRE(cmdline_word("a b=c", &out));
    CHECK_EQ(out, "\"a b=c\"");
    CHECK_EQ(first_word(out), "a b=c");
    REQUIRE(cmdline_word("t=a\tb", &out));
    CHECK_EQ(first_word(out), "t=a\tb");
    REQUIRE(cmdline_word("mem=2048M", &out));
    CHECK_EQ(out, "mem=2048M");
    // what the command line cannot carry
    out = "kept";
    CHECK(!cmdline_word("vanrt=/a \"b\"", &out));
    CHECK(!cmdline_word("vanrt=/a\nb", &out));
    CHECK(!cmdline_word("", &out));
    CHECK_EQ(out, "kept");
}

// Guest RAM under a process memory limit: as requested when it fits with
// the margin, else the most that does in 256 MiB steps, none below the minimum
TEST(guest_ram_under_a_memory_limit)
{
    using van::runtime::fit_guest_ram;
    // an iPhone with increased-memory-limit (6136 MiB available at launch)
    CHECK_EQ(fit_guest_ram(4096, 6136), 4096ull);
    CHECK_EQ(fit_guest_ram(6144, 6136), 4352ull);
    // without it (3369 MiB)
    CHECK_EQ(fit_guest_ram(4096, 3369), 1792ull);
    CHECK_EQ(fit_guest_ram(1500, 3369), 1500ull);
    // the margin and the minimum
    CHECK_EQ(fit_guest_ram(4096, 1536 + 1024), 1024ull);
    CHECK_EQ(fit_guest_ram(4096, 1536 + 1023), 0ull);
    CHECK_EQ(fit_guest_ram(4096, 0), 0ull);
}

// An instance's boot (src/instance.h): boot.json to the kernel's command
// line and the option file; paths with whitespace in double quotes
TEST(instance_plan_and_paths_with_spaces)
{
    char tmpl[] = "/tmp/van-instance-XXXXXX";
    REQUIRE(mkdtemp(tmpl) != nullptr);
    const std::string base = absolute_path(tmpl);  // the plan's paths are real ones
    const std::string vm = base + "/Application Support/vm one";
    REQUIRE(std::system(("mkdir -p '" + vm + "'").c_str()) == 0);
    const std::string initrd = vm + "/initrd.img";
    {
        std::ofstream(initrd) << "ramdisk";
        std::ofstream(vm + "/boot.json") << R"({"format": 2, "ram_mib": 2048, "kernel_cmdline": "a=1  b=2",
            "initrd": {"path": ")" << initrd << R"("}})";
    }
    InstanceOptions o;
    o.vm = vm;
    o.logs = vm + "/logs";
    o.extensions = "android";
    o.ext = {"android.gfx=/lib/x"};
    o.working_set = "none";
    InstancePlan plan;
    std::string err;
    REQUIRE(plan_instance(o, &plan, &err));
    CHECK_EQ(plan.mem_mib, 2048ull);
    CHECK_EQ(plan.cmdline(), "initrd=\"" + initrd + "\" umlmode=engine mem=2048M vanrt=\"" + vm +
                                 "/logs/vanrt.conf\" console=hvc0 a=1 b=2");
    CHECK_EQ(plan.option_file, vm + "/logs/vanrt.conf");
    // the kernel's host reads the paths back with their spaces
    CHECK_EQ(cmdline_value(plan.cmdline(), "initrd="), initrd);
    CHECK_EQ(cmdline_value(plan.cmdline(), "vanrt="), plan.option_file);
    // the option file names the paths with their spaces
    std::ifstream in(plan.option_file);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("boot_json = " + vm + "/boot.json\n") != std::string::npos);
    CHECK(text.find("console.hvc0 = append:" + vm + "/logs/console.log\n") != std::string::npos);
    CHECK(text.find("ext.android.gfx = /lib/x\n") != std::string::npos);
    // a path the command line cannot carry is refused
    o.logs = vm + "/logs \"2\"";
    CHECK(!plan_instance(o, &plan, &err));
    CHECK(err.find("cannot carry") != std::string::npos);
    REQUIRE(std::system(("rm -rf '" + base + "'").c_str()) == 0);
}

// The instance's lock (src/instance.h): one holder at a time, also within a
// process, and the same lock as the images library's (its snapshots refuse
// while the runtime holds it, and the runtime refuses a start meanwhile)
TEST(instance_lock)
{
    char tmpl[] = "/tmp/van-instance-lock-XXXXXX";
    REQUIRE(mkdtemp(tmpl) != nullptr);
    const std::string vm = tmpl;
    std::string err;
    const int fd = lock_instance(vm, &err);
    REQUIRE(fd >= 0);
    CHECK_EQ(lock_instance(vm, &err), -1);
    CHECK(err.find("is in use") != std::string::npos);
#if VAN_RUNTIME_TEST_IMAGES
    CHECK(!van::images::InstanceLock::try_lock(vm).has_value());
#endif
    close(fd);
#if VAN_RUNTIME_TEST_IMAGES
    {
        auto images_lock = van::images::InstanceLock::try_lock(vm);
        CHECK(images_lock.has_value());
        CHECK_EQ(lock_instance(vm, &err), -1);
    }
#endif
    const int again = lock_instance(vm, &err);
    CHECK(again >= 0);
    close(again);
    CHECK_EQ(lock_instance(vm + "/missing", &err), -1);
    CHECK(err.find("cannot open") != std::string::npos);
    REQUIRE(std::system(("rm -rf '" + vm + "'").c_str()) == 0);
}

// van-run's kernel process holds the instance's lock too
// (src/instance_lock_spawn.h): a process spawned with the file actions
// keeps the instance locked after the spawner's descriptor is closed (as
// when van-run is killed) and until it exits; also when the spawner's lock
// is on kKernelLockFd itself
TEST(instance_lock_kernel_process)
{
    for (int on_target = 0; on_target < 2; on_target++) {
        char tmpl[] = "/tmp/van-instance-lock-XXXXXX";
        REQUIRE(mkdtemp(tmpl) != nullptr);
        const std::string vm = tmpl;
        std::string err;
        int fd = lock_instance(vm, &err);
        REQUIRE(fd >= 0);
        if (on_target) {
            REQUIRE(dup2(fd, kKernelLockFd) == kKernelLockFd);
            REQUIRE(fcntl(kKernelLockFd, F_SETFD, FD_CLOEXEC) == 0);
            close(fd);
            fd = kKernelLockFd;
        }
        posix_spawn_file_actions_t fa;
        REQUIRE(posix_spawn_file_actions_init(&fa) == 0);
        fd = add_lock_to_spawn(&fa, fd, &err);
        REQUIRE(fd >= 0);
        CHECK(fd != kKernelLockFd);
        // a child as the kernel process is one: an exec, no wait for it
        std::string sleep = "sleep", seconds = "60";
        char* argv[] = {sleep.data(), seconds.data(), nullptr};
        pid_t pid = -1;
        REQUIRE(posix_spawnp(&pid, "sleep", &fa, nullptr, argv, environ) == 0);
        posix_spawn_file_actions_destroy(&fa);
        close(fd);
        CHECK_EQ(lock_instance(vm, &err), -1);
        CHECK(err.find("is in use") != std::string::npos);
#if VAN_RUNTIME_TEST_IMAGES
        CHECK(!van::images::InstanceLock::try_lock(vm).has_value());
#endif
        REQUIRE(kill(pid, SIGKILL) == 0);
        int status = 0;
        REQUIRE(waitpid(pid, &status, 0) == pid);
        const int again = lock_instance(vm, &err);
        CHECK(again >= 0);
        close(again);
        REQUIRE(std::system(("rm -rf '" + vm + "'").c_str()) == 0);
    }
}
