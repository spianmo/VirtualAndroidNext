# SPDX-License-Identifier: GPL-2.0-or-later
"""An independent reader of images/profiles/*.profile for the script tests.

Format (images/README.md): '#' comment lines, '[section]' headers,
'key = value', 'key += value' (append to a space-separated list), and
'include = file' lines before the first section. A comment is a whole line: a
value containing whitespace followed by '#' is an error.
"""
from __future__ import annotations

import re
from pathlib import Path

PLACEHOLDER = re.compile(r"\$\{([^}?]+)(\?)?\}")
TRAILING_COMMENT = re.compile(r"[ \t]#")


def load(path: Path, depth: int = 0) -> dict[str, str]:
    if depth > 8:
        raise ValueError(f"{path}: includes nested too deeply")
    values: dict[str, str] = {}
    section = ""
    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("["):
            if not line.endswith("]"):
                raise ValueError(f"{path}:{lineno}: bad section header")
            section = line[1:-1].strip()
            continue
        if "=" not in line:
            raise ValueError(f"{path}:{lineno}: expected key = value")
        key, value = line.split("=", 1)
        append = key.endswith("+")
        key = key.rstrip("+").strip()
        value = value.strip()
        if TRAILING_COMMENT.search(value):
            raise ValueError(f"{path}:{lineno}: '#' after a value: comments must be on their own line")
        if not section:
            if key != "include":
                raise ValueError(f"{path}:{lineno}: only include before the first section")
            values.update(load(path.parent / value, depth + 1))
            continue
        full = f"{section}.{key}"
        if append and values.get(full):
            values[full] = (values[full] + " " + value).strip()
        else:
            values[full] = value
    return values


def disk_mmio(values: dict[str, str], slot: int) -> int:
    """board.disk_mmio_base + slot * board.disk_mmio_stride."""
    return int(values["board.disk_mmio_base"], 16) + slot * int(values["board.disk_mmio_stride"], 16)


def expand_mmio(values: dict[str, str], value: str) -> str:
    """Replaces ${mmio.vda} .. ${mmio.vde} (lower-case hex, no 0x)."""
    for slot, name in enumerate(("vda", "vdb", "vdc", "vdd", "vde")):
        value = value.replace("${mmio." + name + "}", f"{disk_mmio(values, slot):x}")
    return value


def section(values: dict[str, str], name: str) -> dict[str, str]:
    prefix = name + "."
    return {k[len(prefix):]: v for k, v in values.items() if k.startswith(prefix)}


def load_dir(directory: Path) -> dict[str, dict[str, str]]:
    out = {}
    for f in sorted(directory.glob("*.profile")):
        v = load(f)
        out[v["profile.id"]] = v
    return out


def api_key(api: str) -> tuple[int, int]:
    major, _, minor = api.rstrip("x").partition(".")
    return int(major), int(minor or 0)
