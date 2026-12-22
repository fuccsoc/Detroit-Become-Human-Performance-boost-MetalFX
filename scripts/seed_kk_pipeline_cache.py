#!/usr/bin/env python3
"""Generate a minimal 320-byte Quantic Dream (QDCH) + Vulkan VkPipelineCache.bin
seed for KosmicKrisp so Detroit: Become Human skips the 99,453-pipeline cold
precompilation screen and compiles only the shaders actually needed per chapter
on demand (cached persistently by Mesa disk_cache + Metal 4 MTL4Archive).

NEVER touches VkPipelineCache.mvk.bin (MoltenVK's 994 MB cache).

Usage:
  python3 scripts/seed_kk_pipeline_cache.py             # Always write fresh seed
  python3 scripts/seed_kk_pipeline_cache.py --if-needed # Only seed if missing or UUID mismatch
"""

import argparse
import os
import re
import struct
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_DIR = os.path.dirname(SCRIPT_DIR)
DEFAULT_WRAPPER = os.path.expanduser("~/Applications/Sikarugir/Steam.app")
WRAPPER = os.environ.get("DETROIT_WRAPPER", DEFAULT_WRAPPER)
GAME_DIR = os.environ.get(
    "DETROIT_GAME_DIR",
    os.path.join(
        WRAPPER,
        "Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human",
    ),
)
SHADER_CACHE_DIR = os.path.join(GAME_DIR, "ShaderCache")
ACTIVE_GROUP_FILE = os.path.join(SHADER_CACHE_DIR, ".active_cache_group")
OUT_PATH = os.path.join(SHADER_CACHE_DIR, "VkPipelineCache.bin")
KK_ICD = os.path.join(PROJECT_DIR, "backends/kosmickrisp-universal/kosmickrisp_universal_icd.json")


def query_kk_props():
    env = os.environ.copy()
    env["VK_DRIVER_FILES"] = KK_ICD
    local_loader_dir = os.path.join(PROJECT_DIR, "backends/vulkan-loader")
    local_vkinfo = os.path.join(local_loader_dir, "vulkaninfo")
    if os.path.isfile(local_vkinfo):
        vkinfo_bin = local_vkinfo
        env["DYLD_LIBRARY_PATH"] = local_loader_dir + (":" + env["DYLD_LIBRARY_PATH"] if env.get("DYLD_LIBRARY_PATH") else "")
    else:
        vkinfo_bin = "/usr/local/bin/vulkaninfo"
    out = subprocess.check_output(
        ["arch", "-x86_64", vkinfo_bin],
        env=env,
        stderr=subprocess.DEVNULL,
        text=True,
    )
    m_drv = re.search(r"driverVersion\s*=\s*[\d.]+\s*\((\d+)\)", out)
    m_ven = re.search(r"vendorID\s*=\s*0x([0-9a-fA-F]+)", out)
    m_dev = re.search(r"deviceID\s*=\s*0x([0-9a-fA-F]+)", out)
    m_name = re.search(r"deviceName\s*=\s*(.+)", out)
    m_puuid = re.search(r"pipelineCacheUUID\s*=\s*([0-9a-fA-F-]+)", out)
    m_duuid = re.search(r"deviceUUID\s*=\s*([0-9a-fA-F-]+)", out)

    if not all([m_drv, m_ven, m_dev, m_name, m_puuid, m_duuid]):
        raise RuntimeError("Failed to parse KosmicKrisp properties from vulkaninfo")

    driver_version = int(m_drv.group(1))
    vendor_id = int(m_ven.group(1), 16)
    device_id = int(m_dev.group(1), 16)
    device_name = m_name.group(1).strip().encode("ascii")[:255]
    pipeline_uuid = bytes.fromhex(m_puuid.group(1).replace("-", ""))
    device_uuid = bytes.fromhex(m_duuid.group(1).replace("-", ""))
    assert len(pipeline_uuid) == 16 and len(device_uuid) == 16
    return driver_version, vendor_id, device_id, device_name, device_uuid, pipeline_uuid


def existing_cache_matches(path, expected_puuid, expected_duuid):
    if not os.path.isfile(path):
        return False
    try:
        with open(path, "rb") as f:
            hdr = f.read(320)
        if len(hdr) < 320 or hdr[0:4] != b"HCDQ":
            return False
        cur_duuid = hdr[0x10C:0x11C]
        cur_puuid = hdr[0x12C:0x13C]
        return cur_duuid == expected_duuid and cur_puuid == expected_puuid
    except OSError:
        return False


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--if-needed", action="store_true", help="Only write seed if missing or UUID mismatch")
    args = parser.parse_args()

    if not os.path.isdir(SHADER_CACHE_DIR):
        print(f"ShaderCache directory not found: {SHADER_CACHE_DIR}", file=sys.stderr)
        sys.exit(0)

    if os.path.exists(ACTIVE_GROUP_FILE):
        with open(ACTIVE_GROUP_FILE, "r") as f:
            grp = f.read().strip()
        if grp != "kk":
            print(f"REFUSING: .active_cache_group is '{grp}', not 'kk' (protecting MoltenVK cache!)", file=sys.stderr)
            sys.exit(1)

    driver_version, vendor_id, device_id, device_name, device_uuid, pipeline_uuid = query_kk_props()

    if args.if_needed and existing_cache_matches(OUT_PATH, pipeline_uuid, device_uuid):
        print(f"KosmicKrisp VkPipelineCache.bin already matches UUID {pipeline_uuid.hex()} ({os.path.getsize(OUT_PATH) / (1024*1024):.1f} MB)")
        return

    # Quantic Dream QDCH v5 header (284 bytes):
    #   0x000: magic "HCDQ" (4B)
    #   0x004: version = 5 (4B LE)
    #   0x008: driverVersion (4B LE)
    #   0x00C: deviceName[256] (null-padded)
    #   0x10C: deviceUUID[16]
    qdch = (
        b"HCDQ"
        + struct.pack("<II", 5, driver_version)
        + device_name.ljust(256, b"\x00")
        + device_uuid
    )
    assert len(qdch) == 284

    # Standard Vulkan VkPipelineCacheHeaderVersionOne (32 bytes) + Mesa count=0 (4 bytes):
    #   headerSize=32, headerVersion=1, vendorID, deviceID, pipelineCacheUUID[16], count=0
    vk_hdr = struct.pack("<IIII", 32, 1, vendor_id, device_id) + pipeline_uuid + struct.pack("<I", 0)
    assert len(vk_hdr) == 36

    blob = qdch + vk_hdr
    with open(OUT_PATH, "wb") as f:
        f.write(blob)

    print(
        f"Wrote {len(blob)}-byte KosmicKrisp QDCH seed -> {OUT_PATH}\n"
        f"  deviceName={device_name.decode()} driverVersion={driver_version} "
        f"vendor=0x{vendor_id:x} device=0x{device_id:x}\n"
        f"  deviceUUID={device_uuid.hex()} pipelineCacheUUID={pipeline_uuid.hex()}"
    )


if __name__ == "__main__":
    main()
