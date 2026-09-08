#!/usr/bin/env bash
# ==============================================================================
# scripts/trace_linux_storage.sh - Linux Storage Subsystem Diagnostic Script
#
# Inspects:
#   - Block device queue parameters (/sys/block/*/queue/)
#   - Linux VM writeback tunables (/proc/sys/vm/)
#   - I/O schedulers and blk-mq hardware queues
#   - Block storage topology (lsblk, iostat)
# ==============================================================================

set -euo pipefail

OS="$(uname -s)"

echo "================================================================================"
echo "         BLOCKFORGE: LINUX KERNEL STORAGE SUBSYSTEM DIAGNOSTICS                 "
echo "  Host: $(hostname) | OS: ${OS} ($(uname -r)) | Arch: $(uname -m)             "
echo "================================================================================"

if [ "${OS}" = "Linux" ]; then
    echo -e "\n[1] Virtual Memory (VM) Dirty Page Writeback Tunables (/proc/sys/vm/):"
    echo "--------------------------------------------------------------------------------"
    printf "  %-32s : %s\n" "vm.dirty_ratio" "$(cat /proc/sys/vm/dirty_ratio 2>/dev/null || echo N/A) %"
    printf "  %-32s : %s\n" "vm.dirty_background_ratio" "$(cat /proc/sys/vm/dirty_background_ratio 2>/dev/null || echo N/A) %"
    printf "  %-32s : %s\n" "vm.dirty_bytes" "$(cat /proc/sys/vm/dirty_bytes 2>/dev/null || echo N/A) bytes"
    printf "  %-32s : %s\n" "vm.dirty_background_bytes" "$(cat /proc/sys/vm/dirty_background_bytes 2>/dev/null || echo N/A) bytes"
    printf "  %-32s : %s\n" "vm.dirty_expire_centisecs" "$(cat /proc/sys/vm/dirty_expire_centisecs 2>/dev/null || echo N/A) (10ms units)"
    printf "  %-32s : %s\n" "vm.dirty_writeback_centisecs" "$(cat /proc/sys/vm/dirty_writeback_centisecs 2>/dev/null || echo N/A) (10ms units)"

    echo -e "\n[2] Block Device Queue Configurations (/sys/block/*/queue/):"
    echo "--------------------------------------------------------------------------------"
    printf "| %-12s | %-16s | %-10s | %-10s | %-12s | %-6s |\n" \
           "Device" "Scheduler" "HW Queues" "nr_requests" "max_sectors" "Rot?"
    echo "|--------------|------------------|------------|------------|--------------|--------|"

    for dev_path in /sys/block/*; do
        dev=$(basename "${dev_path}")
        # Skip loop and ram devices
        if [[ "${dev}" =~ ^(loop|ram) ]]; then
            continue
        fi

        sched="$(cat "${dev_path}/queue/scheduler" 2>/dev/null | tr '\n' ' ' | sed 's/.*\[\([^]]*\)\].*/\1/' || echo "N/A")"
        nr_req="$(cat "${dev_path}/queue/nr_requests" 2>/dev/null || echo "N/A")"
        hw_queues="$(cat "${dev_path}/queue/n_hw_queues" 2>/dev/null || echo "1")"
        max_sec="$(cat "${dev_path}/queue/max_sectors_kb" 2>/dev/null || echo "N/A")"
        rot="$(cat "${dev_path}/queue/rotational" 2>/dev/null || echo "N/A")"

        printf "| %-12s | %-16s | %-10s | %-10s | %-12s | %-6s |\n" \
               "${dev}" "${sched}" "${hw_queues}" "${nr_req}" "${max_sec} KB" "$([ "$rot" = "1" ] && echo "HDD" || echo "SSD")"
    done

    echo -e "\n[3] Storage Block Hierarchy & Topology:"
    echo "--------------------------------------------------------------------------------"
    if command -v lsblk >/dev/null 2>&1; then
        lsblk -o NAME,MAJ:MIN,RM,SIZE,RO,TYPE,MOUNTPOINTS
    else
        echo "lsblk not available."
    fi

else
    echo -e "\n>>> [NOTICE] Running on macOS (${OS})."
    echo ">>> Linux sysfs (/sys/block/) and procfs (/proc/sys/vm/) are Linux-specific."
    echo ">>> Below is an architectural reference configuration for production Linux servers:"
    echo "--------------------------------------------------------------------------------"
    echo "[1] Linux Kernel VM Writeback Baseline (Ubuntu 24.04 LTS):"
    echo "  vm.dirty_ratio                   : 20 %"
    echo "  vm.dirty_background_ratio        : 10 %"
    echo "  vm.dirty_expire_centisecs        : 3000 (30 seconds)"
    echo "  vm.dirty_writeback_centisecs     : 500 (5 seconds)"
    echo ""
    echo "[2] High-Performance Storage Production Configuration (BlockForge Recommended):"
    echo "  vm.dirty_ratio                   : 8 %"
    echo "  vm.dirty_background_ratio        : 3 %"
    echo "  vm.dirty_background_bytes        : 268435456 bytes (256 MiB)"
    echo "  vm.dirty_bytes                   : 1073741824 bytes (1024 MiB)"
    echo "  vm.dirty_expire_centisecs        : 1000 (10 seconds)"
    echo "  vm.dirty_writeback_centisecs     : 100 (1 second)"
    echo ""
    echo "[3] NVMe Controller blk-mq Reference (/sys/block/nvme0n1/queue/):"
    echo "  Scheduler                        : [none] mq-deadline kyber bfq"
    echo "  Hardware Submission Queues       : 32 (1 queue per logical CPU core)"
    echo "  Queue Depth (nr_requests)        : 1024 requests per hardware queue"
    echo "  Max Transfer Size (max_sectors)  : 1280 KB"
    echo "  Physical Sector Size             : 4096 bytes"
    echo "  Rotational                       : 0 (Non-volatile Flash SSD)"
fi

echo "================================================================================"
echo ">>> Storage diagnostic scan completed successfully. <<<"
