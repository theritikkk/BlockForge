#!/usr/bin/env bash
# ==============================================================================
# BlockForge NVMe & ZNS Experimentation Harness
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
EMU_BIN="${REPO_ROOT}/bin/bf_nvme_emu"

DEVICE="${1:-auto}"

echo "================================================================================"
echo "  BLOCKFORGE NVME & ZNS RESEARCH EXPERIMENTATION HARNESS"
echo "================================================================================"

USE_LIVE_NVME=0
if [[ "${DEVICE}" != "auto" ]] && [[ -e "${DEVICE}" ]]; then
    USE_LIVE_NVME=1
    echo "Target Device: Live NVMe Device (${DEVICE})"
elif [[ -e "/dev/nvme0n1" ]] && command -v nvme &>/dev/null; then
    USE_LIVE_NVME=1
    DEVICE="/dev/nvme0n1"
    echo "Target Device: Detected local kernel NVMe block device (${DEVICE})"
else
    echo "Target Subsystem: BlockForge High-Fidelity Userspace NVMe Emulator"
    if [[ ! -x "${EMU_BIN}" ]]; then
        echo "Building BlockForge tools..."
        make -C "${REPO_ROOT}" build_all
    fi
fi

echo "--------------------------------------------------------------------------------"

if [[ "${USE_LIVE_NVME}" -eq 1 ]]; then
    echo ">>> Step 1: Querying NVMe Controller Information (nvme id-ctrl)..."
    nvme id-ctrl "${DEVICE}" | head -n 25 || true

    echo ""
    echo ">>> Step 2: Querying Namespace Geometry (nvme id-ns)..."
    nvme id-ns "${DEVICE}" | head -n 20 || true

    echo ""
    echo ">>> Step 3: Fetching SMART / Health Information Log (nvme smart-log)..."
    nvme smart-log "${DEVICE}" || true

    if [[ -e "/dev/nvme0n2" ]]; then
        echo ""
        echo ">>> Step 4: Inspecting Zoned Namespace (ZNS /dev/nvme0n2)..."
        nvme zns report-zones /dev/nvme0n2 || true
    fi
else
    echo ">>> Step 1: Controller Topology & Namespace Configuration"
    "${EMU_BIN}" status

    echo ""
    echo ">>> Step 2: Baseline NVMe SMART / Health Log (Log ID 0x02)"
    "${EMU_BIN}" smart

    echo ""
    echo ">>> Step 3: Initial ZNS Zone Report (NSID 2)"
    "${EMU_BIN}" zone report

    echo ""
    echo ">>> Step 4: Executing ZNS Sequential Write on Zone 0 (WP = 0, Length = 16 blocks)..."
    "${EMU_BIN}" io write 2 0 16

    echo ""
    echo ">>> Step 5: Verifying Zone State & Write Pointer Advancement..."
    "${EMU_BIN}" zone report

    echo ""
    echo ">>> Step 6: Demonstrating ZNS Out-of-Order Write Constraint:"
    echo "    Attempting non-sequential write at SLBA 32 while Zone 0 WP is at 16..."
    "${EMU_BIN}" io write 2 32 8 || true

    echo ""
    echo ">>> Step 7: Resetting Zone 0 (nvme zns reset-zone)..."
    "${EMU_BIN}" zone reset 0

    echo ""
    echo ">>> Step 8: Verifying Zone State Returned to EMPTY and WP = 0..."
    "${EMU_BIN}" zone report

    echo ""
    echo ">>> Step 9: Post-Workload SMART Log Telemetry Verification:"
    "${EMU_BIN}" smart

    echo ""
    echo ">>> Step 10: Comparative I/O Benchmark (Conventional vs. ZNS):"
    "${EMU_BIN}" bench
fi

echo "================================================================================"
echo "  NVMe & ZNS Experimentation Suite Completed Successfully!"
echo "================================================================================"
