#!/usr/bin/env python3
"""Reversible Depth-of-Field (cutscene blur) fix for Detroit: Become Human on macOS / MoltenVK.

Applies the two documented MoltenVK-Detroit workarounds cleanly with automatic backups:
  1. Sets "DEPTH_OF_FIELD": 0 in GraphicOptions.JSON (backing up GraphicOptions.JSON.backup-before-blur-patch).
  2. Patches the single byte in DetroitBecomeHuman.exe:
       41 C7 83 40 01 00 00 31 00 00  ->  7F C7 83 40 01 00 00 31 00 00
     (backing up DetroitBecomeHuman.exe.backup-before-blur-patch).

Usage:
  python3 scripts/patch_detroit_dof.py --check
  python3 scripts/patch_detroit_dof.py --apply
  python3 scripts/patch_detroit_dof.py --revert
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import sys
from pathlib import Path

ORIG_BYTES = bytes.fromhex("41 C7 83 40 01 00 00 31 00 00")
PATCH_BYTES = bytes.fromhex("7F C7 83 40 01 00 00 31 00 00")
BACKUP_SUFFIX = ".backup-before-blur-patch"


def default_game_dir(wrapper: str | None) -> Path:
    env_game = os.environ.get("DETROIT_GAME_DIR")
    if env_game:
        return Path(env_game)
    if wrapper or os.environ.get("DETROIT_WRAPPER"):
        w = Path(wrapper or os.environ["DETROIT_WRAPPER"])
        return w / "Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human"
    sikarugir = Path.home() / "Applications/Sikarugir/Steam.app/Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human"
    if sikarugir.is_dir():
        return sikarugir
    cx_bottle = os.environ.get("DETROIT_CX_BOTTLE", "Steam")
    return Path.home() / f"Library/Application Support/CrossOver/Bottles/{cx_bottle}/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human"


def find_occurrences(data: bytes, needle: bytes) -> list[int]:
    offsets = []
    start = 0
    while True:
        idx = data.find(needle, start)
        if idx == -1:
            break
        offsets.append(idx)
        start = idx + 1
    return offsets


def check_status(exe_path: Path, cfg_path: Path) -> int:
    print(f"Game dir: {exe_path.parent}")
    if not exe_path.is_file():
        print(f"ERROR: Executable not found: {exe_path}", file=sys.stderr)
        return 1

    data = exe_path.read_bytes()
    orig_hits = find_occurrences(data, ORIG_BYTES)
    patch_hits = find_occurrences(data, PATCH_BYTES)
    backup_exe = exe_path.with_name(exe_path.name + BACKUP_SUFFIX)

    if len(orig_hits) == 1 and len(patch_hits) == 0:
        print(f"DetroitBecomeHuman.exe: UNPATCHED (exact match at offset 0x{orig_hits[0]:X})")
    elif len(patch_hits) == 1 and len(orig_hits) == 0:
        print(f"DetroitBecomeHuman.exe: PATCHED (offset 0x{patch_hits[0]:X}, backup={'yes' if backup_exe.exists() else 'no'})")
    else:
        print(f"DetroitBecomeHuman.exe: UNKNOWN pattern state (orig_hits={len(orig_hits)}, patch_hits={len(patch_hits)})")

    if cfg_path.is_file():
        try:
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            adv = cfg.get("GRAPHIC_OPTIONS", {}).get("ADVANCED_OPTIONS", {})
            print(f"GraphicOptions.JSON: DEPTH_OF_FIELD = {adv.get('DEPTH_OF_FIELD', '<missing>')}")
        except Exception as e:
            print(f"GraphicOptions.JSON: parse error ({e})")
    else:
        print(f"GraphicOptions.JSON: not found at {cfg_path}")
    return 0


def apply_patch(exe_path: Path, cfg_path: Path) -> int:
    if not exe_path.is_file():
        print(f"ERROR: Executable not found: {exe_path}", file=sys.stderr)
        return 1

    data = exe_path.read_bytes()
    orig_hits = find_occurrences(data, ORIG_BYTES)
    patch_hits = find_occurrences(data, PATCH_BYTES)
    backup_exe = exe_path.with_name(exe_path.name + BACKUP_SUFFIX)

    if len(patch_hits) == 1 and len(orig_hits) == 0:
        print(f"DetroitBecomeHuman.exe is already patched at 0x{patch_hits[0]:X}.")
    elif len(orig_hits) == 1:
        if not backup_exe.exists():
            shutil.copy2(exe_path, backup_exe)
            print(f"Created backup: {backup_exe}")
        off = orig_hits[0]
        patched = data[:off] + PATCH_BYTES + data[off + len(ORIG_BYTES):]
        tmp_exe = exe_path.with_name(exe_path.name + ".tmp-dof")
        tmp_exe.write_bytes(patched)
        shutil.copystat(exe_path, tmp_exe)
        os.replace(tmp_exe, exe_path)
        print(f"Patched DetroitBecomeHuman.exe at 0x{off:X} (0x41 -> 0x7F).")
    else:
        print(
            f"ERROR: Expected exactly 1 occurrence of DoF signature, found orig={len(orig_hits)} patched={len(patch_hits)}. Aborting exe patch.",
            file=sys.stderr,
        )
        return 2

    if cfg_path.is_file():
        raw = cfg_path.read_text(encoding="utf-8")
        cfg = json.loads(raw)
        adv = cfg.setdefault("GRAPHIC_OPTIONS", {}).setdefault("ADVANCED_OPTIONS", {})
        cur = adv.get("DEPTH_OF_FIELD")
        if cur != 0:
            backup_cfg = cfg_path.with_name(cfg_path.name + BACKUP_SUFFIX)
            if not backup_cfg.exists():
                shutil.copy2(cfg_path, backup_cfg)
                print(f"Created backup: {backup_cfg}")
            adv["DEPTH_OF_FIELD"] = 0
            cfg_path.write_text(json.dumps(cfg, indent=4) + "\n", encoding="utf-8")
            print(f"Updated GraphicOptions.JSON: DEPTH_OF_FIELD {cur} -> 0")
        else:
            print("GraphicOptions.JSON already has DEPTH_OF_FIELD = 0.")
    else:
        print(f"Note: {cfg_path} not found; launch game once or create it manually.")
    return 0


def revert_patch(exe_path: Path, cfg_path: Path) -> int:
    backup_exe = exe_path.with_name(exe_path.name + BACKUP_SUFFIX)
    if backup_exe.is_file():
        shutil.copy2(backup_exe, exe_path)
        print(f"Restored {exe_path} from {backup_exe}")
    else:
        data = exe_path.read_bytes()
        patch_hits = find_occurrences(data, PATCH_BYTES)
        if len(patch_hits) == 1:
            off = patch_hits[0]
            restored = data[:off] + ORIG_BYTES + data[off + len(PATCH_BYTES):]
            exe_path.write_bytes(restored)
            print(f"Reverted DetroitBecomeHuman.exe at 0x{off:X} (0x7F -> 0x41).")
        else:
            print("No executable backup found and patched byte pattern not uniquely matched.")

    backup_cfg = cfg_path.with_name(cfg_path.name + BACKUP_SUFFIX)
    if backup_cfg.is_file():
        shutil.copy2(backup_cfg, cfg_path)
        print(f"Restored {cfg_path} from {backup_cfg}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply/check/revert Detroit: Become Human cutscene DoF blur fix")
    ap.add_argument("--wrapper", help="Path to Sikarugir Steam.app wrapper")
    ap.add_argument("--game-dir", help="Explicit path to Detroit Become Human game directory")
    grp = ap.add_mutually_exclusive_group(required=True)
    grp.add_argument("--check", action="store_true", help="Check current patch status")
    grp.add_argument("--apply", action="store_true", help="Apply DoF blur fix with automatic backups")
    grp.add_argument("--revert", action="store_true", help="Revert DoF blur fix from backups")
    args = ap.parse_args()

    game_dir = Path(args.game_dir) if args.game_dir else default_game_dir(args.wrapper)
    exe_path = game_dir / "DetroitBecomeHuman.exe"
    cfg_path = game_dir / "GraphicOptions.JSON"

    if args.check:
        return check_status(exe_path, cfg_path)
    if args.apply:
        return apply_patch(exe_path, cfg_path)
    return revert_patch(exe_path, cfg_path)


if __name__ == "__main__":
    sys.exit(main())
