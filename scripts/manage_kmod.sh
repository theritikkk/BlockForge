#!/usr/bin/env bash
# ==============================================================================
# BlockForge Kernel Module Lifecycle Management Script
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
KERNEL_DIR="${REPO_ROOT}/kernel"
MODULE_NAME="blockforge_mod"
KO_FILE="${KERNEL_DIR}/${MODULE_NAME}.ko"
DEV_NODE="/dev/blockforge_ctrl"
SYSFS_DIR="/sys/class/blockforge/blockforge_ctrl"

print_usage() {
    echo "Usage: $0 {build|clean|load|unload|reload|status}"
    echo ""
    echo "Commands:"
    echo "  build   - Compile ${MODULE_NAME}.ko against host kernel headers"
    echo "  clean   - Clean kernel module build artifacts"
    echo "  load    - Insert kernel module (insmod) and set device permissions"
    echo "  unload  - Remove kernel module (rmmod)"
    echo "  reload  - Unload and reload kernel module"
    echo "  status  - Check kernel module state, devnode, sysfs, and dmesg log"
    echo ""
}

check_linux() {
    if [[ "$(uname -s)" != "Linux" ]]; then
        echo ">>> [NOTICE] Current OS is $(uname -s). Out-of-tree Linux kernel modules (.ko)"
        echo ">>> require a native Linux kernel environment with kernel headers installed."
        echo ">>> For cross-platform development, BlockForge userspace client and tools"
        echo ">>> run seamlessly in high-fidelity in-memory kernel emulation mode."
        return 1
    fi
    return 0
}

cmd_build() {
    echo "=== Building BlockForge Kernel Module (${MODULE_NAME}) ==="
    if ! check_linux; then
        exit 0
    fi

    if [[ ! -d "/lib/modules/$(uname -r)/build" ]]; then
        echo "Error: Linux kernel headers not found at /lib/modules/$(uname -r)/build."
        echo "Install headers via: sudo apt install linux-headers-$(uname -r)"
        exit 1
    fi

    make -C "${KERNEL_DIR}" all
    echo "Build completed successfully: ${KO_FILE}"
}

cmd_clean() {
    echo "=== Cleaning BlockForge Kernel Module Build Artifacts ==="
    make -C "${KERNEL_DIR}" clean
}

cmd_load() {
    echo "=== Loading BlockForge Kernel Module ==="
    if ! check_linux; then
        exit 1
    fi

    if [[ ! -f "${KO_FILE}" ]]; then
        echo "Module ${KO_FILE} not found. Running build first..."
        cmd_build
    fi

    if lsmod | grep -q "^${MODULE_NAME}"; then
        echo "Module ${MODULE_NAME} is already loaded."
    else
        echo "Inserting module: sudo insmod ${KO_FILE}"
        sudo insmod "${KO_FILE}"
    fi

    # Ensure device node permissions
    if [[ -e "${DEV_NODE}" ]]; then
        sudo chmod 0666 "${DEV_NODE}"
        echo "Device node ${DEV_NODE} configured (0666)."
    else
        echo "Warning: Device node ${DEV_NODE} not immediately detected."
    fi
}

cmd_unload() {
    echo "=== Unloading BlockForge Kernel Module ==="
    if ! check_linux; then
        exit 1
    fi

    if lsmod | grep -q "^${MODULE_NAME}"; then
        echo "Removing module: sudo rmmod ${MODULE_NAME}"
        sudo rmmod "${MODULE_NAME}"
        echo "Module unloaded successfully."
    else
        echo "Module ${MODULE_NAME} is not currently loaded."
    fi
}

cmd_status() {
    echo "================================================================================"
    echo "             BlockForge Kernel Module Status & Diagnostics                      "
    echo "================================================================================"

    if [[ "$(uname -s)" != "Linux" ]]; then
        echo "Host OS           : $(uname -s) ($(uname -m)) [Non-Linux / Emulation Mode]"
        echo "Kernel Build Dir  : N/A"
        echo "Module File       : ${KO_FILE}"
        echo "Device Node       : ${DEV_NODE} (Emulated in userspace)"
        echo ""
        echo "To test the BlockForge control interface on this machine, run:"
        echo "  ./bin/bf_ctl version"
        echo "  ./bin/bf_ctl status"
        echo "  ./bin/bf_ctl ping"
        echo "  ./bin/bf_ctl sysfs"
        return 0
    fi

    echo "Host OS           : Linux $(uname -r) ($(uname -m))"
    echo "Kernel Build Dir  : /lib/modules/$(uname -r)/build"
    echo "Module File (.ko) : $(test -f "${KO_FILE}" && echo "Present (${KO_FILE})" || echo "Not Built")"
    echo ""

    echo "--- Kernel Module (lsmod) ---"
    if lsmod | grep -q "^${MODULE_NAME}"; then
        lsmod | grep -E "(Module|${MODULE_NAME})"
    else
        echo "Status: NOT LOADED"
    fi
    echo ""

    echo "--- Character Device Node (${DEV_NODE}) ---"
    if [[ -e "${DEV_NODE}" ]]; then
        ls -l "${DEV_NODE}"
    else
        echo "Status: Character device node not present"
    fi
    echo ""

    echo "--- Virtual Block Device Node (/dev/blockforge0) ---"
    if [[ -e "/dev/blockforge0" ]]; then
        ls -l /dev/blockforge0*
        lsblk /dev/blockforge0 2>/dev/null || true
    else
        echo "Status: Block device node not present"
    fi
    echo ""

    echo "--- Block Device Sysfs (/sys/block/blockforge0/) ---"
    if [[ -d "/sys/block/blockforge0" ]]; then
        echo "  size (sectors)     : $(cat /sys/block/blockforge0/size 2>/dev/null || echo 'N/A')"
        echo "  logical block size : $(cat /sys/block/blockforge0/queue/logical_block_size 2>/dev/null || echo 'N/A')"
        echo "  hw queues          : $(cat /sys/block/blockforge0/queue/n_hw_queues 2>/dev/null || echo 'N/A')"
        echo "  scheduler          : $(cat /sys/block/blockforge0/queue/scheduler 2>/dev/null || echo 'N/A')"
    fi
    echo ""

    echo "--- Sysfs Attributes (${SYSFS_DIR}) ---"
    if [[ -d "${SYSFS_DIR}" ]]; then
        for attr in "${SYSFS_DIR}"/*; do
            if [[ -f "${attr}" ]]; then
                echo "  $(basename "${attr}") = $(cat "${attr}" 2>/dev/null || echo "<unreadable>")"
            fi
        done
    else
        echo "Status: Sysfs directory not present"
    fi
    echo ""

    echo "--- Kernel Ring Buffer Log (dmesg) ---"
    sudo dmesg | grep -i "${MODULE_NAME}" | tail -n 10 || true
    echo ""
}

ACTION="${1:-help}"

case "${ACTION}" in
    build)
        cmd_build
        ;;
    clean)
        cmd_clean
        ;;
    load)
        cmd_load
        ;;
    unload)
        cmd_unload
        ;;
    reload)
        cmd_unload || true
        cmd_load
        ;;
    status)
        cmd_status
        ;;
    help|--help|-h)
        print_usage
        ;;
    *)
        echo "Unknown command: ${ACTION}"
        print_usage
        exit 1
        ;;
esac
