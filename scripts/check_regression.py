#!/usr/bin/env python3
"""
scripts/check_regression.py - Automated Performance Regression Detection

Compares benchmark results between a baseline JSON report and a current JSON report.
Flags regressions if:
  - Throughput (MB/s) drops by more than the allowed threshold (default: 5.0%)
  - Tail Latency p99 (us) spikes by more than the allowed threshold (default: 10.0%)

Usage:
  python3 scripts/check_regression.py <baseline.json> <current.json> [options]
"""

import argparse
import json
import sys

# ANSI Colors
COLOR_RESET = "\033[0m"
COLOR_GREEN = "\033[32m"
COLOR_RED = "\033[31m"
COLOR_YELLOW = "\033[33m"
COLOR_CYAN = "\033[36m"
COLOR_BOLD = "\033[1m"


def load_report(filepath: str) -> dict:
    try:
        with open(filepath, "r", encoding="utf-8") as f:
            data = json.load(f)
            return data
    except Exception as e:
        print(f"Error loading report from {filepath}: {e}", file=sys.stderr)
        sys.exit(2)


def main():
    parser = argparse.ArgumentParser(
        description="BlockForge Performance Regression Detector"
    )
    parser.add_argument("baseline", help="Path to baseline benchmark JSON report")
    parser.add_argument("current", help="Path to current benchmark JSON report")
    parser.add_argument(
        "--throughput-threshold",
        type=float,
        default=0.05,
        help="Max allowable throughput drop fraction (default: 0.05 = 5%%)",
    )
    parser.add_argument(
        "--latency-threshold",
        type=float,
        default=0.10,
        help="Max allowable p99 latency increase fraction (default: 0.10 = 10%%)",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Print full details for every benchmark",
    )

    args = parser.parse_args()

    base_data = load_report(args.baseline)
    curr_data = load_report(args.current)

    base_map = {b["name"]: b for b in base_data.get("benchmarks", [])}
    curr_map = {b["name"]: b for b in curr_data.get("benchmarks", [])}

    all_keys = list(base_map.keys())
    if not all_keys:
        print("No benchmarks found in baseline report!", file=sys.stderr)
        sys.exit(2)

    regressions = []
    improvements = []
    comparisons = []

    for name in all_keys:
        if name not in curr_map:
            continue

        b = base_map[name]
        c = curr_map[name]

        b_tp = b.get("throughput_mb_s", 0.0)
        c_tp = c.get("throughput_mb_s", 0.0)
        b_p99 = b.get("lat_p99_us", 0.0)
        c_p99 = c.get("lat_p99_us", 0.0)
        b_iops = b.get("iops", 0.0)
        c_iops = c.get("iops", 0.0)

        # Throughput delta % (positive = improvement, negative = drop)
        tp_delta_pct = ((c_tp - b_tp) / b_tp * 100.0) if b_tp > 0 else 0.0
        # Latency delta % (positive = increase/degradation, negative = improvement)
        lat_delta_pct = ((c_p99 - b_p99) / b_p99 * 100.0) if b_p99 > 0 else 0.0

        is_tp_regression = c_tp < (b_tp * (1.0 - args.throughput_threshold))
        is_lat_regression = c_p99 > (b_p99 * (1.0 + args.latency_threshold))

        status = "PASS"
        if is_tp_regression and is_lat_regression:
            status = "REGRESSION (TP + LAT)"
            regressions.append(
                f"{name}: Throughput dropped {abs(tp_delta_pct):.1f}%, p99 latency increased {lat_delta_pct:.1f}%"
            )
        elif is_tp_regression:
            status = "REGRESSION (TP)"
            regressions.append(
                f"{name}: Throughput dropped {abs(tp_delta_pct):.1f}% (exceeds {args.throughput_threshold*100:.1f}% threshold)"
            )
        elif is_lat_regression:
            status = "REGRESSION (LAT)"
            regressions.append(
                f"{name}: p99 latency increased {lat_delta_pct:.1f}% (exceeds {args.latency_threshold*100:.1f}% threshold)"
            )
        elif tp_delta_pct > 10.0 or lat_delta_pct < -10.0:
            status = "IMPROVED"
            improvements.append(
                f"{name}: Throughput +{tp_delta_pct:.1f}%, p99 latency {lat_delta_pct:.1f}%"
            )

        comparisons.append({
            "name": name,
            "b_tp": b_tp,
            "c_tp": c_tp,
            "tp_delta": tp_delta_pct,
            "b_p99": b_p99,
            "c_p99": c_p99,
            "lat_delta": lat_delta_pct,
            "status": status,
            "is_regression": (is_tp_regression or is_lat_regression),
        })

    # Display comparison table
    print("\n" + "=" * 115)
    print(f"{COLOR_BOLD}                        BLOCKFORGE PERFORMANCE REGRESSION ANALYSIS{COLOR_RESET}")
    print("=" * 115)
    print(
        f"Baseline: {args.baseline} | Current: {args.current}\n"
        f"Thresholds: Max Throughput Drop = {args.throughput_threshold * 100.0:.1f}% | "
        f"Max p99 Latency Increase = {args.latency_threshold * 100.0:.1f}%"
    )
    print("-" * 115)
    print(
        f"| {'Benchmark Case':<36} | {'Base MB/s':>10} | {'Curr MB/s':>10} | {'TP Δ%':>8} | "
        f"{'Base p99':>9} | {'Curr p99':>9} | {'p99 Δ%':>8} | {'Status':<14} |"
    )
    print("|" + "-" * 38 + "|" + "-" * 12 + "|" + "-" * 12 + "|" + "-" * 10 + "|" + "-" * 11 + "|" + "-" * 11 + "|" + "-" * 10 + "|" + "-" * 16 + "|")

    for cmp in comparisons:
        color = COLOR_GREEN
        if cmp["is_regression"]:
            color = COLOR_RED
        elif cmp["status"] == "IMPROVED":
            color = COLOR_CYAN

        status_str = f"{color}{cmp['status']:<14}{COLOR_RESET}"
        print(
            f"| {cmp['name']:<36} | {cmp['b_tp']:>10.1f} | {cmp['c_tp']:>10.1f} | {cmp['tp_delta']:>+7.1f}% | "
            f"{cmp['b_p99']:>8.1f}u | {cmp['c_p99']:>8.1f}u | {cmp['lat_delta']:>+7.1f}% | {status_str} |"
        )

    print("=" * 115 + "\n")

    if improvements:
        print(f"{COLOR_CYAN}{COLOR_BOLD}Performance Gains Detected ({len(improvements)}):{COLOR_RESET}")
        for imp in improvements:
            print(f"  + {imp}")
        print()

    if regressions:
        print(f"{COLOR_RED}{COLOR_BOLD}FAILED: {len(regressions)} Performance Regressions Detected!{COLOR_RESET}")
        for reg in regressions:
            print(f"  ! {reg}")
        print()
        sys.exit(1)
    else:
        print(f"{COLOR_GREEN}{COLOR_BOLD}PASSED: Zero performance regressions detected across {len(comparisons)} benchmarks.{COLOR_RESET}\n")
        sys.exit(0)


if __name__ == "__main__":
    main()
