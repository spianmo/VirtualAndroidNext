// SPDX-License-Identifier: GPL-2.0-or-later
//
// Flattened device tree (FDT, DTB format): an in-memory tree, a writer
// (version 17) and a strict reader (versions 16 and 17). Written from the Devicetree Specification
// v0.4, chapter 5. Children and properties keep insertion order, which is the
// order Linux unflattens and probes them in.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace van::devices {

struct FdtProperty {
    std::string name;
    std::vector<uint8_t> value;

    // Big-endian cells; nothing if the length is not a multiple of 4.
    std::optional<std::vector<uint32_t>> cells() const;
    std::optional<uint32_t> u32() const;
    std::optional<uint64_t> u64() const;
    // A single NUL-terminated string.
    std::optional<std::string> string() const;
    // A list of NUL-terminated strings ("compatible").
    std::optional<std::vector<std::string>> strings() const;
};

class FdtNode {
public:
    explicit FdtNode(std::string name) : name_(std::move(name)) {}

    const std::string& name() const { return name_; }
    // The node name without the unit address ("virtio_mmio" for
    // "virtio_mmio@a003600").
    std::string_view base_name() const;

    // Appends a child; the reference stays valid as long as the node lives.
    FdtNode& add_child(std::string name);
    FdtNode* child(std::string_view name);
    const FdtNode* child(std::string_view name) const;
    const std::vector<std::unique_ptr<FdtNode>>& children() const { return children_; }

    // Setting an existing property replaces its value in place.
    void set(std::string name, std::vector<uint8_t> value);
    void set_empty(std::string name) { set(std::move(name), {}); }
    void set_u32(std::string name, uint32_t value);
    void set_u64(std::string name, uint64_t value);
    void set_cells(std::string name, std::span<const uint32_t> cells);
    void set_cells(std::string name, std::initializer_list<uint32_t> cells);
    void set_string(std::string name, std::string_view value);
    void set_strings(std::string name, std::span<const std::string> values);
    void set_strings(std::string name, std::initializer_list<std::string_view> values);

    const FdtProperty* prop(std::string_view name) const;
    const std::vector<FdtProperty>& props() const { return props_; }

private:
    std::string name_;
    std::vector<FdtProperty> props_;
    std::vector<std::unique_ptr<FdtNode>> children_;
};

struct FdtReservation {
    uint64_t address = 0;
    uint64_t size = 0;
};

class Fdt {
public:
    static constexpr uint32_t kMagic = 0xd00dfeed;
    static constexpr uint32_t kVersion = 17;
    static constexpr uint32_t kLastCompatibleVersion = 16;

    FdtNode& root() { return root_; }
    const FdtNode& root() const { return root_; }

    std::vector<FdtReservation> reservations;
    uint32_t boot_cpuid_phys = 0;

    // "/" or "/firmware/android". Components match full node names.
    const FdtNode* find(std::string_view path) const;

    // DTB blob, version 17.
    std::vector<uint8_t> serialize() const;

    // Parses and validates a blob (version 16 or 17; a version-16 structure
    // block is bounded by the block after it or by totalsize). On failure
    // returns nothing and, if `error` is set, a description.
    static std::optional<Fdt> parse(std::span<const uint8_t> blob, std::string* error = nullptr);

private:
    FdtNode root_{""};
};

}  // namespace van::devices
