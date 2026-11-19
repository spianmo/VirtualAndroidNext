// SPDX-License-Identifier: GPL-2.0-or-later
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <unistd.h>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/blk.h"
#include "van/devices/virtio/mmio_transport.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::Buf;
using van_test::FakeGuest;
using van_test::VirtioDriver;

namespace {

constexpr uint64_t kWanted = feature_bit(blk::kFeatureSegMax) | feature_bit(blk::kFeatureBlkSize) |
                             feature_bit(blk::kFeatureRo) | feature_bit(blk::kFeatureFlush) |
                             feature_bit(blk::kFeatureDiscard) | feature_bit(blk::kFeatureWriteZeroes) |
                             feature_bit(kFeatureRingIndirectDesc) | feature_bit(kFeatureRingEventIdx);

struct BlkRig {
    FakeGuest guest{8 << 20};
    IrqController irqs;
    VirtioBlk blk;
    VirtioMmioTransport transport;
    VirtioDriver driver;

    BlkRig(BlockBackend& backend, VirtioBlkConfig config)
        : blk(backend, std::move(config)),
          transport(guest.memory, IrqLine(&irqs, 91), &blk),
          driver(transport, guest)
    {
    }

    // One request the way virtio_blk.c builds it: header, data, status.
    uint8_t request(uint32_t type, uint64_t sector, uint64_t data, uint32_t len, bool data_writable,
                    bool indirect = true, uint32_t* used_len = nullptr)
    {
        const uint64_t hdr = guest.alloc(16);
        const uint64_t status = guest.alloc(1);
        guest.put<uint32_t>(hdr, type);
        guest.put<uint32_t>(hdr + 4, 0);
        guest.put<uint64_t>(hdr + 8, sector);
        guest.put<uint8_t>(status, 0xff);
        std::vector<Buf> bufs{{hdr, 16, false}};
        if (len) bufs.push_back(Buf{data, len, data_writable});
        bufs.push_back(Buf{status, 1, true});
        driver.submit(0, bufs, indirect);
        uint32_t id = 0, l = 0;
        if (!driver.queues[0]->get_used(id, l)) return 0xee;
        if (used_len) *used_len = l;
        return guest.get<uint8_t>(status);
    }
};

uint64_t cfg64(VirtioMmioTransport& t, uint32_t off)
{
    return t.mmio_read(mmio_reg::kConfig + off, 4) | (t.mmio_read(mmio_reg::kConfig + off + 4, 4) << 32);
}

uint32_t cfg32(VirtioMmioTransport& t, uint32_t off)
{
    return static_cast<uint32_t>(t.mmio_read(mmio_reg::kConfig + off, 4));
}

std::string scratch_file(const char* name, uint64_t size)
{
    const char* dir = std::getenv("VAN_TEST_SCRATCH");
    std::string path = std::string(dir ? dir : "/tmp") + "/" + name;
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(size)) != 0) path.clear();
    if (fd >= 0) ::close(fd);
    return path;
}

}  // namespace

TEST(config_space_and_features)
{
    MemoryBlockBackend disk(64 << 20);
    VirtioBlkConfig c;
    c.serial = "system";
    BlkRig rig(disk, c);
    const uint64_t f = rig.driver.device_features();
    CHECK(f & feature_bit(blk::kFeatureSegMax));
    CHECK(f & feature_bit(blk::kFeatureBlkSize));
    CHECK(f & feature_bit(blk::kFeatureFlush));
    CHECK(f & feature_bit(blk::kFeatureDiscard));
    CHECK(f & feature_bit(blk::kFeatureWriteZeroes));
    CHECK(!(f & feature_bit(blk::kFeatureRo)));
    CHECK(!(f & feature_bit(blk::kFeatureMq)));
    CHECK_EQ(cfg64(rig.transport, blk::kConfigCapacity), (64u << 20) / 512);
    CHECK_EQ(cfg32(rig.transport, blk::kConfigSegMax), 254u);
    CHECK_EQ(cfg32(rig.transport, blk::kConfigBlkSize), 512u);
    CHECK_EQ(cfg32(rig.transport, blk::kConfigMaxDiscardSectors), 0x3fffffu);
    CHECK_EQ(cfg32(rig.transport, blk::kConfigMaxDiscardSeg), 1u);
    CHECK_EQ(cfg32(rig.transport, blk::kConfigDiscardSectorAlignment), 1u);
    CHECK_EQ(cfg32(rig.transport, blk::kConfigMaxWriteZeroesSectors), 0x3fffffu);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + blk::kConfigWriteZeroesMayUnmap, 1), 1u);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + blk::kConfigNumQueues, 2), 1u);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfigGeneration, 4), 0u);
}

TEST(read_write_round_trip)
{
    MemoryBlockBackend disk(1 << 20);
    BlkRig rig(disk, {});
    REQUIRE(rig.driver.probe(kWanted, {128}));
    const uint64_t buf = rig.guest.alloc(4096, 4096);
    for (int i = 0; i < 4096; i++) rig.guest.put<uint8_t>(buf + static_cast<uint64_t>(i), static_cast<uint8_t>(i * 7));
    CHECK_EQ(rig.request(blk::kTypeOut, 8, buf, 4096, false), blk::kStatusOk);
    CHECK_EQ(disk.data()[8 * 512 + 1], 7u);
    const uint64_t back = rig.guest.alloc(4096, 4096);
    uint32_t used = 0;
    CHECK_EQ(rig.request(blk::kTypeIn, 8, back, 4096, true, false, &used), blk::kStatusOk);
    CHECK_EQ(used, 4097u);  // data plus the status byte
    CHECK(std::memcmp(rig.guest.host(buf), rig.guest.host(back), 4096) == 0);
    CHECK(rig.irqs.latched(91));
    CHECK_EQ(rig.blk.completed_requests(), 2u);
}

TEST(segments_spanning_guest_memory_regions)
{
    MemoryBlockBackend disk(1 << 20);
    BlkRig rig(disk, {});
    rig.guest.add_ram(0x80000000, 0x1000);
    rig.guest.add_ram(0x80001000, 0x1000);  // adjacent, separate host buffer
    REQUIRE(rig.driver.probe(kWanted, {128}));
    std::memset(disk.data().data(), 0x3c, 8192);
    CHECK_EQ(rig.request(blk::kTypeIn, 0, 0x80000800, 4096, true), blk::kStatusOk);
    CHECK_EQ(rig.guest.get<uint8_t>(0x80000800), 0x3cu);
    CHECK_EQ(rig.guest.get<uint8_t>(0x800017ff), 0x3cu);
    // Data in a hole fails with an I/O error, not a crash.
    CHECK_EQ(rig.request(blk::kTypeIn, 0, 0x80001800, 4096, true), blk::kStatusIoErr);
}

TEST(bounds_and_unaligned_requests)
{
    MemoryBlockBackend disk(64 * 512);
    BlkRig rig(disk, {});
    REQUIRE(rig.driver.probe(kWanted, {128}));
    const uint64_t buf = rig.guest.alloc(4096);
    CHECK_EQ(rig.request(blk::kTypeIn, 63, buf, 512, true), blk::kStatusOk);
    CHECK_EQ(rig.request(blk::kTypeIn, 63, buf, 1024, true), blk::kStatusIoErr);
    CHECK_EQ(rig.request(blk::kTypeIn, 64, buf, 512, true), blk::kStatusIoErr);
    CHECK_EQ(rig.request(blk::kTypeOut, ~0ull, buf, 512, false), blk::kStatusIoErr);
    CHECK_EQ(rig.request(blk::kTypeOut, 0, buf, 100, false), blk::kStatusIoErr);
    CHECK_EQ(rig.request(99, 0, 0, 0, false), blk::kStatusUnsupported);
}

TEST(flush_and_get_id)
{
    MemoryBlockBackend disk(1 << 20);
    VirtioBlkConfig c;
    c.serial = "0123456789abcdefghijKLMN";  // only 20 bytes are reported
    BlkRig rig(disk, c);
    REQUIRE(rig.driver.probe(kWanted, {128}));
    CHECK_EQ(rig.request(blk::kTypeFlush, 0, 0, 0, false), blk::kStatusOk);
    const uint64_t id = rig.guest.alloc(20);
    uint32_t used = 0;
    CHECK_EQ(rig.request(blk::kTypeGetId, 0, id, 20, true, true, &used), blk::kStatusOk);
    CHECK_EQ(used, 21u);
    CHECK(std::memcmp(rig.guest.host(id), "0123456789abcdefghij", 20) == 0);
}

TEST(discard_and_write_zeroes)
{
    MemoryBlockBackend disk(1 << 20);
    std::memset(disk.data().data(), 0x55, disk.data().size());
    BlkRig rig(disk, {});
    REQUIRE(rig.driver.probe(kWanted, {128}));
    const uint64_t range = rig.guest.alloc(16);
    rig.guest.put<uint64_t>(range, 4);
    rig.guest.put<uint32_t>(range + 8, 2);
    rig.guest.put<uint32_t>(range + 12, 0);
    CHECK_EQ(rig.request(blk::kTypeDiscard, 0, range, 16, false), blk::kStatusOk);
    CHECK_EQ(disk.data()[4 * 512], 0u);
    CHECK_EQ(disk.data()[6 * 512 - 1], 0u);
    CHECK_EQ(disk.data()[6 * 512], 0x55u);
    rig.guest.put<uint64_t>(range, 10);
    rig.guest.put<uint32_t>(range + 12, blk::kWriteZeroesFlagUnmap);
    CHECK_EQ(rig.request(blk::kTypeWriteZeroes, 0, range, 16, false), blk::kStatusOk);
    CHECK_EQ(disk.data()[10 * 512], 0u);
    // Discard has no flags; two segments exceed max_discard_seg = 1.
    CHECK_EQ(rig.request(blk::kTypeDiscard, 0, range, 16, false), blk::kStatusUnsupported);
    const uint64_t two = rig.guest.alloc(32);
    CHECK_EQ(rig.request(blk::kTypeDiscard, 0, two, 32, false), blk::kStatusUnsupported);
    // Beyond the capacity.
    rig.guest.put<uint64_t>(range, 2047);
    rig.guest.put<uint32_t>(range + 8, 2);
    rig.guest.put<uint32_t>(range + 12, 0);
    CHECK_EQ(rig.request(blk::kTypeWriteZeroes, 0, range, 16, false), blk::kStatusIoErr);
}

TEST(read_only_disk)
{
    MemoryBlockBackend disk(1 << 20);
    VirtioBlkConfig c;
    c.read_only = true;
    BlkRig rig(disk, c);
    const uint64_t f = rig.driver.device_features();
    CHECK(f & feature_bit(blk::kFeatureRo));
    CHECK(!(f & feature_bit(blk::kFeatureDiscard)));
    CHECK(!(f & feature_bit(blk::kFeatureWriteZeroes)));
    REQUIRE(rig.driver.probe(kWanted, {128}));
    const uint64_t buf = rig.guest.alloc(512);
    CHECK_EQ(rig.request(blk::kTypeOut, 0, buf, 512, false), blk::kStatusIoErr);
    CHECK_EQ(rig.request(blk::kTypeIn, 0, buf, 512, true), blk::kStatusOk);
    // A read-only backend forces it too.
    MemoryBlockBackend rom(4096, true);
    VirtioBlk ro(rom, {});
    CHECK(ro.read_only());
}

TEST(malformed_requests_need_reset)
{
    MemoryBlockBackend disk(1 << 20);
    BlkRig rig(disk, {});
    REQUIRE(rig.driver.probe(kWanted, {128}));
    // A request without a status byte.
    const uint64_t hdr = rig.guest.alloc(16);
    rig.driver.submit(0, {{hdr, 16, false}});
    CHECK(rig.transport.status() & kStatusNeedsReset);
}

TEST(file_backend)
{
    const std::string path = scratch_file("disk.img", 1 << 20);
    REQUIRE(!path.empty());
    std::string error;
    auto file = FileBlockBackend::open(path, false, &error);
    REQUIRE(file != nullptr);
    CHECK_EQ(file->size_bytes(), 1u << 20);
    BlkRig rig(*file, {});
    REQUIRE(rig.driver.probe(kWanted, {128}));
    const uint64_t buf = rig.guest.alloc(64 * 1024, 4096);
    for (int i = 0; i < 64 * 1024; i++) rig.guest.put<uint8_t>(buf + static_cast<uint64_t>(i), static_cast<uint8_t>(i ^ 0x5a));
    CHECK_EQ(rig.request(blk::kTypeOut, 16, buf, 64 * 1024, false), blk::kStatusOk);
    CHECK_EQ(rig.request(blk::kTypeFlush, 0, 0, 0, false), blk::kStatusOk);
    const uint64_t back = rig.guest.alloc(64 * 1024, 4096);
    CHECK_EQ(rig.request(blk::kTypeIn, 16, back, 64 * 1024, true), blk::kStatusOk);
    CHECK(std::memcmp(rig.guest.host(buf), rig.guest.host(back), 64 * 1024) == 0);

    // Discard (hole punch, or zero fill) then reads as zeroes, also when
    // the range is not file-system-block aligned.
    const uint64_t range = rig.guest.alloc(16);
    rig.guest.put<uint64_t>(range, 17);
    rig.guest.put<uint32_t>(range + 8, 100);
    rig.guest.put<uint32_t>(range + 12, 0);
    CHECK_EQ(rig.request(blk::kTypeDiscard, 0, range, 16, false), blk::kStatusOk);
    CHECK_EQ(rig.request(blk::kTypeIn, 16, back, 64 * 1024, true), blk::kStatusOk);
    CHECK_EQ(rig.guest.get<uint8_t>(back + 511), static_cast<uint8_t>(511 ^ 0x5a));
    bool zero = true;
    for (uint64_t i = 512; i < 101 * 512; i++) zero = zero && rig.guest.get<uint8_t>(back + i) == 0;
    CHECK(zero);
    CHECK_EQ(rig.guest.get<uint8_t>(back + 101 * 512), static_cast<uint8_t>((101 * 512) ^ 0x5a));
    rig.guest.put<uint64_t>(range, 200);
    rig.guest.put<uint32_t>(range + 8, 3);
    CHECK_EQ(rig.request(blk::kTypeWriteZeroes, 0, range, 16, false), blk::kStatusOk);

    // Read-only open refuses writes.
    auto ro = FileBlockBackend::open(path, true, &error);
    REQUIRE(ro != nullptr);
    const HostRange r{rig.guest.host(buf), 512};
    CHECK(!ro->write(0, std::span<const HostRange>(&r, 1)));
    CHECK(ro->read(0, std::span<const HostRange>(&r, 1)));
    CHECK(!FileBlockBackend::open(path + ".missing", true, &error));
    CHECK(!error.empty());
    ::unlink(path.c_str());
}
