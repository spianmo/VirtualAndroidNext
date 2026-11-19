# SPDX-License-Identifier: GPL-2.0-or-later
"""Synthetic stock-image archives for the script tests (no Google files)."""
from __future__ import annotations

import gzip
import struct
import zipfile
from pathlib import Path


def gpt_image(parts: list[tuple[str, int]], ext4_partition: int = -1) -> bytes:
    first = 2048
    total = first + sum(n for _, n in parts) + 34
    img = bytearray(total * 512)
    img[510:512] = b"\x55\xaa"
    hdr = bytearray(92)
    hdr[0:8] = b"EFI PART"
    struct.pack_into("<IIQQQQQII", hdr, 8, 0x00010000, 92, 0, 1, total - 1, 34, total - 34, 0, 0)
    struct.pack_into("<QII", hdr, 72, 2, 128, 128)
    img[512:512 + 92] = hdr
    lba = first
    for i, (name, sectors) in enumerate(parts):
        e = 1024 + i * 128
        img[e] = 0xAF
        img[e + 16] = i + 1
        struct.pack_into("<QQ", img, e + 32, lba, lba + sectors - 1)
        encoded = name.encode("utf-16-le")
        img[e + 56:e + 56 + len(encoded)] = encoded
        if i == ext4_partition:
            img[lba * 512 + 1080:lba * 512 + 1082] = b"\x53\xef"
        lba += sectors
    return bytes(img)


def newc(entries: list[tuple[str, int, bytes]]) -> bytes:
    out = bytearray()
    ino = 1
    for name, mode, data in entries + [("TRAILER!!!", 0, b"")]:
        nm = name.encode() + b"\0"
        out += b"070701" + "".join(f"{v:08X}" for v in (
            ino if name != "TRAILER!!!" else 0, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nm), 0)).encode()
        out += nm
        out += b"\0" * (-len(out) % 4)
        out += data
        out += b"\0" * (-len(out) % 4)
        ino += 1
    return bytes(out)


VBMETA = ("# androidboot.vbmeta.size=6784\nmajor_version: 2\n"
          'param: "androidboot.vbmeta.size=6784"\n'
          'param: "androidboot.vbmeta.hash_alg=sha256"\n'
          'param: "androidboot.vbmeta.digest=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"\n')


def write_api37_zip(path: Path) -> None:
    ramdisk = gzip.compress(newc([("init", 0o100750, b"\x7fELF fake"),
                                  ("lib", 0o40755, b""), ("lib/modules", 0o40755, b""),
                                  ("lib/modules/modules.load", 0o100644, b"virtio_blk.ko\n")]), mtime=0)
    files = {
        "source.properties": ("Pkg.Revision=6\nAndroidVersion.ApiLevel=37.0\nAndroidVersion.ExtensionLevel=22\n"
                              "SystemImage.Abi=arm64-v8a\nSystemImage.TagId=default\n"),
        "build.prop": "ro.build.id=SYNTH.1\nro.build.version.sdk=37\n",
        "advancedFeatures.ini": "VirtioVsockPipe = on\n",
        "VerifiedBootParams.textproto": VBMETA,
        "kernel_cmdline.txt": "8250.nr_uarts=1\n",
        "kernel-ranchu": b"\x1f\x8b fake kernel",
        "ramdisk.img": ramdisk,
        "system.img": gpt_image([("vbmeta", 64), ("super", 2048)]),
        "vendor.img": gpt_image([("vendor", 256)], 0),
        "encryptionkey.img": gpt_image([("metadata", 512)], 0),
        "data/empty_data_disk": "keep the data partition empty\n",
    }
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in files.items():
            info = zipfile.ZipInfo("arm64-v8a/" + name, (2008, 1, 1, 0, 0, 0))
            info.external_attr = 0o100644 << 16
            info.compress_type = zipfile.ZIP_STORED if name == "ramdisk.img" else zipfile.ZIP_DEFLATED
            z.writestr(info, data)
