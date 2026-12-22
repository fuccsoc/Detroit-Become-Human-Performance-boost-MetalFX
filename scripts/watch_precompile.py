#!/usr/bin/env python3
"""Live terminal dashboard for Detroit: Become Human Metal 4 (KosmicKrisp) shader precompilation."""

from __future__ import annotations

import csv
import glob
import os
import re
import subprocess
import sys
import time
from collections import deque
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
_CX_BOTTLE = os.environ.get("DETROIT_CX_BOTTLE", "Steam")
GAME_DIR = Path(
    os.environ.get(
        "DETROIT_GAME_DIR",
        str(
            Path.home()
            / f"Library/Application Support/CrossOver/Bottles/{_CX_BOTTLE}/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human"
        ),
    )
)
TOTAL_PIPELINES = 99453  # Full Detroit: Become Human upfront precompile count

RE_SHADER = re.compile(
    r"\[kk-shader-stats t=([\d.]+)s active=(\d+) peak=(\d+)\]\s+"
    r"compile=(\d+)\s+deser_hits=(\d+)\s*\|\s*nir_msl=([\d.]+)ms.*?mtl_gfx=([\d.]+)ms"
)
RE_PSO = re.compile(
    r"\[kk-mtl4-stats t=([\d.]+)s pso=(\d+)\]\s+"
    r"lib_hits=(\d+)\s+lib_misses=(\d+)\s+\(([\d.]+)%"
)
RE_FLUSH = re.compile(r"\[kk-mtl4-cache t=([\d.]+)s\]\s+Flushed in ([\d.]+)ms.*pso=(\d+)")


def find_latest_log() -> Path | None:
    logs = sorted(PROJECT_DIR.glob("logs/*kosmickrisp*.log"), key=lambda p: p.stat().st_mtime, reverse=True)
    return logs[0] if logs else None


def fmt_duration(sec: float) -> str:
    if sec < 0 or sec > 86400 * 7:
        return "--:--"
    s = int(round(sec))
    h, rem = divmod(s, 3600)
    m, s = divmod(rem, 60)
    if h > 0:
        return f"{h}ч {m:02d}м {s:02d}с"
    return f"{m}м {s:02d}с"


def parse_log(log_path: Path):
    samples = []  # list of (t, count)
    state = {
        "t": 0.0,
        "count": 0,
        "pso": 0,
        "compile": 0,
        "deser_hits": 0,
        "active": 0,
        "peak": 0,
        "lib_hits": 0,
        "lib_misses": 0,
        "lib_hit_pct": 0.0,
        "last_flush_pso": 0,
        "last_flush_ms": 0.0,
    }
    try:
        text = log_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return state, samples

    for line in text.splitlines():
        m = RE_SHADER.search(line)
        if m:
            t = float(m.group(1))
            active, peak = int(m.group(2)), int(m.group(3))
            comp, deser = int(m.group(4)), int(m.group(5))
            tot = comp + deser
            state["t"] = max(state["t"], t)
            state["active"] = active
            state["peak"] = peak
            state["compile"] = comp
            state["deser_hits"] = deser
            if tot > state["count"]:
                state["count"] = tot
                samples.append((t, tot))
            continue

        m = RE_PSO.search(line)
        if m:
            t = float(m.group(1))
            pso = int(m.group(2))
            state["t"] = max(state["t"], t)
            state["pso"] = pso
            state["lib_hits"] = int(m.group(3))
            state["lib_misses"] = int(m.group(4))
            state["lib_hit_pct"] = float(m.group(5))
            if pso > state["count"]:
                state["count"] = pso
                samples.append((t, pso))
            continue

        m = RE_FLUSH.search(line)
        if m:
            state["last_flush_ms"] = float(m.group(2))
            state["last_flush_pso"] = int(m.group(3))

    return state, samples


def read_latest_mem(run_id: str) -> tuple[float, float] | None:
    mem_csv = PROJECT_DIR / "benchmarks" / run_id / "memory.csv"
    if not mem_csv.is_file():
        return None
    try:
        lines = mem_csv.read_text(encoding="utf-8", errors="replace").strip().splitlines()
        if len(lines) < 2:
            return None
        parts = lines[-1].split(",")
        return float(parts[1]), float(parts[2])
    except Exception:
        return None


def is_detroit_running() -> tuple[bool, float]:
    try:
        out = subprocess.check_output(
            ["ps", "-eo", "pcpu,args"], text=True, stderr=subprocess.DEVNULL
        )
        for line in out.splitlines():
            if "DetroitBecomeHuman.exe" in line:
                parts = line.strip().split(None, 1)
                return True, float(parts[0])
    except Exception:
        pass
    return False, 0.0


def main() -> int:
    log_path = Path(sys.argv[1]) if len(sys.argv) > 1 else find_latest_log()
    if not log_path or not log_path.is_file():
        print("Лог KosmicKrisp не найден.")
        return 1

    run_id = log_path.stem
    cache_bin = GAME_DIR / "ShaderCache/VkPipelineCache.bin"
    archives_dir = PROJECT_DIR / "cache/kosmickrisp-mtl4-archives"

    try:
        while True:
            st, samples = parse_log(log_path)
            running, cpu_pct = is_detroit_running()
            mem = read_latest_mem(run_id)

            count = st["count"]
            t_cur = st["t"]
            pct = min(100.0, (count / TOTAL_PIPELINES) * 100.0) if TOTAL_PIPELINES else 0.0

            # Average speed
            avg_rate = (count / t_cur) if t_cur > 1.0 else 0.0

            # Instantaneous / sliding window speed (last ~45s)
            cur_rate = avg_rate
            if len(samples) >= 2:
                t_now, c_now = samples[-1]
                base = samples[0]
                for ts, cs in reversed(samples[:-1]):
                    if t_now - ts >= 20.0:
                        base = (ts, cs)
                        break
                dt = t_now - base[0]
                dc = c_now - base[1]
                if dt > 2.0 and dc >= 0:
                    cur_rate = dc / dt

            remaining = max(0, TOTAL_PIPELINES - count)
            eta_cur = (remaining / cur_rate) if cur_rate > 0.1 else -1.0
            eta_avg = (remaining / avg_rate) if avg_rate > 0.1 else -1.0

            bar_w = 38
            filled = int(round((pct / 100.0) * bar_w))
            bar = "█" * filled + "░" * (bar_w - filled)

            cache_mb = (cache_bin.stat().st_size / (1024 * 1024)) if cache_bin.is_file() else 0.0
            arc_mb = sum(p.stat().st_size for p in archives_dir.glob("*.mtlarc")) / (1024 * 1024) if archives_dir.is_dir() else 0.0

            # Clear screen
            sys.stdout.write("\033[2J\033[H")
            print("╔══════════════════════════════════════════════════════════════╗")
            print("║   Detroit: Become Human — Metal 4 (KosmicKrisp) Precompile   ║")
            print("╚══════════════════════════════════════════════════════════════╝")
            print()
            status = f"РАБОТАЕТ (CPU {cpu_pct:.0f}%)" if running else "ЗАВЕРШЕНО / НЕ ЗАПУЩЕНО"
            print(f"  Статус:       {status}")
            print(f"  Прошло:       {fmt_duration(t_cur)}")
            print()
            print(f"  Прогресс:     [{bar}] {pct:5.1f}%")
            print(f"  Пайплайны:    {count:,} / ~{TOTAL_PIPELINES:,}".replace(",", " "))
            print()
            print(f"  Скорость сейчас:   {cur_rate:6.1f} ш/с  ({cur_rate * 60:6.0f} /мин)")
            print(f"  Средняя скорость:  {avg_rate:6.1f} ш/с  ({avg_rate * 60:6.0f} /мин)")
            print(f"  Осталось (примерно):  {fmt_duration(eta_cur)}  (по средней: {fmt_duration(eta_avg)})")
            print()
            print(f"  Потоки GPU/CPU:    {st['active']} / {st['peak']} активных")
            print(f"  Кэш MTL4 lib_hits: {st['lib_hit_pct']:.1f}% ({st['lib_hits']} хитов / {st['lib_misses']} промахов)")
            print(f"  Кэш Mesa (NIR→MSL): {st['deser_hits']} из кэша / {st['compile']} новых")
            if mem:
                print(f"  Память процесса:   {mem[0] / 1024:.2f} ГБ (RSS {mem[1] / 1024:.2f} ГБ)")
            print(f"  Кэш на диске:      MTL4Archive {arc_mb:.0f} МБ | VkPipelineCache {cache_mb:.0f} МБ")
            print()
            print(f"  Лог: {log_path.name}   (Ctrl+C чтобы закрыть монитор)")
            sys.stdout.flush()

            if not running and count > 1000:
                print("\n  Процесс игры завершился.")
                break
            time.sleep(1.5)
    except KeyboardInterrupt:
        print("\nМонитор закрыт (компиляция в игре продолжает идти).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
