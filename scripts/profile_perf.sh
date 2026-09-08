#!/usr/bin/env bash
# ==============================================================================
# scripts/profile_perf.sh - Hardware Performance Profiling Wrapper
#
# Profiles BlockForge binaries using Linux 'perf stat' PMU hardware counters.
# On macOS or unprivileged environments, runs the command with BlockForge's
# built-in OS performance profiler (bf_perf_profiler).
#
# Usage:
#   ./scripts/profile_perf.sh ./bin/bench_perf_lab --quick
# ==============================================================================

set -euo pipefail

if [ $# -eq 0 ]; then
    echo "Usage: $0 <binary> [arguments...]"
    echo "Example: $0 ./bin/bench_perf_lab --quick"
    exit 1
fi

OS="$(uname -s)"

echo "================================================================================"
echo "  BlockForge Performance Profiler Launcher"
echo "  Host OS: ${OS} ($(uname -m))"
echo "================================================================================"

if [ "${OS}" = "Linux" ]; then
    if command -v perf >/dev/null 2>&1; then
        echo ">>> Linux PMU subsystem detected. Executing under 'perf stat'..."
        echo "--------------------------------------------------------------------------------"
        exec perf stat \
            -e cycles,instructions,cache-references,cache-misses,branches,branch-misses \
            -e context-switches,cpu-migrations,page-faults \
            "$@"
    else
        echo ">>> [NOTICE] Linux 'perf' tool not installed in PATH."
        echo ">>> Install with: sudo apt install linux-tools-common linux-tools-\$(uname -r)"
        echo ">>> Running directly with BlockForge internal bf_perf_profiler..."
        echo "--------------------------------------------------------------------------------"
        exec "$@"
    fi
elif [ "${OS}" = "Darwin" ]; then
    echo ">>> [NOTICE] Running on macOS (Darwin)."
    echo ">>> Linux PMU hardware counters are kernel-specific to Linux."
    echo ">>> BlockForge bf_perf_profiler collects POSIX OS resource counters"
    echo ">>> (CPU time, context switches, page faults, RSS) and internal O(1) latency."
    echo "--------------------------------------------------------------------------------"
    exec "$@"
else
    echo ">>> Running binary on ${OS}..."
    echo "--------------------------------------------------------------------------------"
    exec "$@"
fi
