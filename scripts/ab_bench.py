#!/usr/bin/env python3
"""
A/B Benchmark Runner & Report Generator for Detroit: Become Human on macOS Apple Silicon.

Usage:
  # Print comparison table of all recorded benchmark runs:
  python3 scripts/ab_bench.py report

  # Run an automated A/B suite (e.g. timed boot/compile/render test across backends):
  python3 scripts/ab_bench.py run --backends sdk-mvk detroit-mvk --timeout 60 --draw-stats --label ab_baseline
"""

import argparse
import glob
import json
import os
import subprocess
import sys
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
BENCH_DIR = PROJECT_DIR / "benchmarks"
LAUNCH_SCRIPT = PROJECT_DIR / "scripts" / "launch_detroit.sh"


def load_summaries(filter_str=None):
    runs = []
    for path in sorted(BENCH_DIR.glob("*/summary.json")):
        if filter_str and filter_str not in path.parent.name:
            continue
        try:
            with open(path, "r") as f:
                data = json.load(f)
            data["_dir"] = str(path.parent)
            data["_name"] = path.parent.name
            runs.append(data)
        except Exception as e:
            print(f"Warning: failed to read {path}: {e}", file=sys.stderr)
    return runs


def print_report(runs):
    if not runs:
        print("No benchmark runs found in", BENCH_DIR)
        return

    print("\n=== Detroit: Become Human macOS A/B Benchmark Report ===\n")
    hdr = (
        f"{'Run Label':<38} | {'Time(s)':>7} | {'Frames':>6} | {'AvgFPS':>6} | "
        f"{'1%Low':>6} | {'P99ms':>6} | {'GfxPipe':>7} | {'PipeCPU(s)':>10} | "
        f"{'PeakRAM(MB)':>11} | {'Submits':>7}"
    )
    print(hdr)
    print("-" * len(hdr))
    for r in runs:
        fr = r.get("frames", {})
        ft = fr.get("frametime_ms", {})
        sp = r.get("shaders_and_pipelines", {})
        va = r.get("vulkan_activity", {})
        mem = r.get("memory_mb", {})
        label = r.get("run_label", r.get("_name", "?"))[:38]
        print(
            f"{label:<38} | "
            f"{r.get('elapsed_sec', 0):7.1f} | "
            f"{fr.get('total_presented', 0):6d} | "
            f"{fr.get('avg_fps', 0):6.1f} | "
            f"{fr.get('low_1pct_fps', 0):6.1f} | "
            f"{ft.get('p99', 0):6.1f} | "
            f"{sp.get('graphics_pipelines_created', 0):7d} | "
            f"{sp.get('graphics_pipelines_cpu_total_ms', 0) / 1000.0:10.2f} | "
            f"{mem.get('peak_phys_footprint', 0):11.1f} | "
            f"{va.get('queue_submits', 0):7d}"
        )

    print("\n--- Detailed Metrics per Run ---")
    for r in runs:
        fr = r.get("frames", {})
        ft = fr.get("frametime_ms", {})
        sp = r.get("shaders_and_pipelines", {})
        va = r.get("vulkan_activity", {})
        mem = r.get("memory_mb", {})
        sc = r.get("swapchain", {})
        print(f"\n[{r.get('run_label')}] ICD: {r.get('real_vk_icd')}")
        print(
            f"  Swapchain: {sc.get('last_width', 0)}x{sc.get('last_height', 0)} "
            f"(recreated {sc.get('created_count', 0)}x)"
        )
        print(
            f"  FPS: avg={fr.get('avg_fps', 0):.2f}, median={fr.get('median_fps', 0):.2f}, "
            f"1%low={fr.get('low_1pct_fps', 0):.2f}, 0.1%low={fr.get('low_01pct_fps', 0):.2f}"
        )
        print(
            f"  FrameTime(ms): min={ft.get('min', 0):.2f}, p50={ft.get('p50', 0):.2f}, "
            f"p95={ft.get('p95', 0):.2f}, p99={ft.get('p99', 0):.2f}, max={ft.get('max', 0):.2f} | "
            f"Hitches >33ms={fr.get('hitches_gt_33ms', 0)}, >50ms={fr.get('hitches_gt_50ms', 0)}, >100ms={fr.get('hitches_gt_100ms', 0)}"
        )
        print(
            f"  Shaders/Pipelines: modules={sp.get('shader_modules_created', 0)} "
            f"({sp.get('shader_modules_total_ms', 0):.1f}ms), "
            f"gfx_pipes={sp.get('graphics_pipelines_created', 0)} "
            f"(cpu={sp.get('graphics_pipelines_cpu_total_ms', 0):.1f}ms, "
            f"max={sp.get('graphics_pipelines_max_ms', 0):.1f}ms, "
            f"wall_span={sp.get('graphics_pipelines_wall_span_sec', 0):.1f}s), "
            f"cmp_pipes={sp.get('compute_pipelines_created', 0)} "
            f"({sp.get('compute_pipelines_cpu_total_ms', 0):.1f}ms)"
        )
        print(
            f"  Vulkan Activity: desc_pools={va.get('descriptor_pools_created', 0)}, "
            f"desc_sets={va.get('descriptor_sets_allocated', 0)} "
            f"(oop={va.get('descriptor_alloc_out_of_pool', 0)}, err={va.get('descriptor_alloc_other_err', 0)}), "
            f"submits={va.get('queue_submits', 0)}, cmdbufs={va.get('cmd_buffers_submitted', 0)}, "
            f"draws={va.get('total_draws', 0)}, dispatches={va.get('total_dispatches', 0)}"
        )
        print(
            f"  Unified Memory: peak_phys_footprint={mem.get('peak_phys_footprint', 0):.1f} MB, "
            f"avg_phys_footprint={mem.get('avg_phys_footprint', 0):.1f} MB, "
            f"peak_rss={mem.get('peak_rss', 0):.1f} MB"
        )


def run_suite(args):
    for backend in args.backends:
        cmd = [
            "bash",
            str(LAUNCH_SCRIPT),
            "--backend",
            backend,
            "--timeout",
            str(args.timeout),
        ]
        if args.label:
            cmd += ["--label", args.label]
        if args.draw_stats:
            cmd += ["--draw-stats"]
        if args.debug_mvk:
            cmd += ["--debug-mvk"]
        if args.no_hud:
            cmd += ["--no-hud"]

        print(f"\n>>> Running backend={backend} (timeout={args.timeout}s)...")
        subprocess.run(cmd, check=False)

    runs = load_summaries(args.label if args.label else None)
    print_report(runs)


def main():
    parser = argparse.ArgumentParser(description="Detroit: Become Human macOS A/B Benchmark Tool")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_rep = sub.add_parser("report", help="Print comparison table of recorded runs")
    p_rep.add_argument("--filter", default=None, help="Filter run directory names")

    p_run = sub.add_parser("run", help="Run A/B benchmark across backends")
    p_run.add_argument(
        "--backends",
        nargs="+",
        default=["sdk-mvk", "detroit-mvk"],
        help="Backends to compare",
    )
    p_run.add_argument("--timeout", type=int, default=45, help="Run duration in seconds (0=interactive)")
    p_run.add_argument("--label", default="ab", help="Label for this A/B batch")
    p_run.add_argument("--draw-stats", action="store_true", help="Count draw/dispatch/bind calls")
    p_run.add_argument("--debug-mvk", action="store_true", help="Enable MVK log level 3")
    p_run.add_argument("--no-hud", action="store_true", help="Disable Metal HUD")

    args = parser.parse_args()
    if args.cmd == "report":
        print_report(load_summaries(args.filter))
    elif args.cmd == "run":
        run_suite(args)


if __name__ == "__main__":
    main()
