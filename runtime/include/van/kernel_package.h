/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A kernel package (runtime/README.md, Kernel packages): the way a Darwin
 * host carries the freestanding kernel image. A signed Mach-O image (a
 * dylib or framework that holds nothing else) whose section
 * VAN_KERNEL_PACKAGE_SEGMENT,VAN_KERNEL_PACKAGE_SECTION, aligned to 16 KiB,
 * holds the kernel ELF file from its first byte (padded to 16 KiB), and
 * which exports the function VAN_KERNEL_PACKAGE_ANCHOR, by which the host
 * finds the image's Mach-O header. The host runs the image's read-only
 * part from an alias of the section and copies its writable segments.
 */
#ifndef VAN_KERNEL_PACKAGE_H
#define VAN_KERNEL_PACKAGE_H

#define VAN_KERNEL_PACKAGE_SEGMENT "__TEXT"
#define VAN_KERNEL_PACKAGE_SECTION "__van_kernel"
#define VAN_KERNEL_PACKAGE_ANCHOR "van_kernel_package_anchor"

#endif /* VAN_KERNEL_PACKAGE_H */
