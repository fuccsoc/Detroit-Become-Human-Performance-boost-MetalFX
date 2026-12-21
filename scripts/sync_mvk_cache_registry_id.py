#!/usr/bin/env python3
"""Syncs MoltenVK-Detroit .metallib disk-cache filenames to the current MTLDevice.registryID.

MoltenVK-Detroit embeds MTLDevice.registryID (e.g. 'd00000001000003b0') into every
cached .metallib filename. On macOS, IOKit assigns a new registryID on every reboot,
which invalidates all 28,000+ precompiled .metallib files and triggers a 20-minute
hang/recompilation on the next launch.

This script queries the current GPU's MTLDevice.registryID and renames existing
.metallib cache files in-place (<0.5s) so the cache survives macOS reboots.
"""

from __future__ import annotations

import argparse
import ctypes
import os
import re
import sys
from pathlib import Path

PREFIX_RE = re.compile(r"^(msl-v1-d)([0-9a-f]{16})(-.+)$")


def get_current_metal_registry_id() -> int:
    metal = ctypes.CDLL("/System/Library/Frameworks/Metal.framework/Metal")
    objc = ctypes.CDLL("/usr/lib/libobjc.A.dylib")

    metal.MTLCreateSystemDefaultDevice.restype = ctypes.c_void_p
    metal.MTLCreateSystemDefaultDevice.argtypes = []

    objc.sel_registerName.restype = ctypes.c_void_p
    objc.sel_registerName.argtypes = [ctypes.c_char_p]

    # Call objc_msgSend(device, @selector(registryID)) -> uint64_t
    msg_u64 = ctypes.CFUNCTYPE(ctypes.c_uint64, ctypes.c_void_p, ctypes.c_void_p)(
        ("objc_msgSend", objc)
    )

    dev = metal.MTLCreateSystemDefaultDevice()
    if not dev:
        raise RuntimeError("MTLCreateSystemDefaultDevice() returned NULL")
    sel = objc.sel_registerName(b"registryID")
    reg_id = int(msg_u64(dev, sel))
    if reg_id == 0:
        raise RuntimeError("MTLDevice.registryID returned 0")
    return reg_id


def sync_cache_dir(cache_dir: Path, dry_run: bool = False) -> int:
    if not cache_dir.is_dir():
        return 0

    reg_id = get_current_metal_registry_id()
    cur_hex = f"{reg_id:016x}"

    entries = os.listdir(cache_dir)
    metallibs = [e for e in entries if e.endswith(".metallib")]
    if not metallibs:
        return 0

    renamed = 0
    already_ok = 0
    stems_with_lib: set[str] = set()

    for name in metallibs:
        m = PREFIX_RE.match(name)
        if not m:
            continue
        pre, old_hex, tail = m.groups()
        new_name = f"{pre}{cur_hex}{tail}"
        stems_with_lib.add(new_name[:-9])
        if old_hex == cur_hex:
            already_ok += 1
            continue
        src = cache_dir / name
        dst = cache_dir / new_name
        if not dry_run:
            if not dst.exists():
                os.replace(src, dst)
            else:
                src.unlink(missing_ok=True)
        renamed += 1

    # Remove redundant .metal / .meta source dumps that now have a matching .metallib
    cleaned_src = 0
    for name in entries:
        if name.endswith(".metal"):
            stem = name[:-6]
        elif name.endswith(".meta"):
            stem = name[:-5]
        else:
            continue
        m = PREFIX_RE.match(stem + ".metallib")
        if not m:
            continue
        norm_stem = f"{m.group(1)}{cur_hex}{m.group(3)}"[:-9]
        if norm_stem in stems_with_lib:
            if not dry_run:
                (cache_dir / name).unlink(missing_ok=True)
            cleaned_src += 1

    if renamed > 0 or cleaned_src > 0:
        print(
            f"[detroit-mvk-cache] Synced MTLDevice.registryID -> d{cur_hex}: "
            f"renamed={renamed} kept={already_ok} cleaned_redundant_sources={cleaned_src}"
        )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Sync MoltenVK-Detroit .metallib filenames to current MTLDevice.registryID")
    ap.add_argument("cache_dir", help="Path to detroit-msl-library-cache directory")
    ap.add_argument("--dry-run", action="store_true", help="Print what would change without renaming")
    args = ap.parse_args()
    return sync_cache_dir(Path(args.cache_dir), dry_run=args.dry_run)


if __name__ == "__main__":
    sys.exit(main())
