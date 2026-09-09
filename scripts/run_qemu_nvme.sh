#!/usr/bin/env bash
# ==============================================================================
# BlockForge QEMU Virtual NVMe Multi-Namespace & ZNS Launcher
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
IMAGE_DIR="${REPO_ROOT}/build/qemu_images"

CONV_IMG="${IMAGE_DIR}/nvme_ns1_conv.raw"
ZNS_IMG="${IMAGE_DIR}/nvme_ns2_zns.raw"
CONV_SIZE_MB=64
ZNS_SIZE_MB=256

print_usage() {
    echo "Usage: $0 [OPTIONS]"
    echo ""
    echo "Options:"
    echo "  --dry-run       Generate raw backing images and print QEMU launch command (default)"
    echo "  --create-disks  Create/format raw backing sparse images for NVMe namespaces"
    echo "  --run           Launch QEMU virtual machine with configured NVMe subsystem"
    echo "  --kernel <path> Path to Linux kernel bzImage (required for --run)"
    echo "  --initrd <path> Path to rootfs initramfs (optional for --run)"
    echo "  --help          Display this help message"
    echo ""
}

create_disks() {
    mkdir -p "${IMAGE_DIR}"
    echo "=== Formatting Backing Sparse Images for NVMe Namespaces ==="
    
    if [[ ! -f "${CONV_IMG}" ]]; then
        echo "Creating Conventional NVMe Namespace (NSID 1): ${CONV_IMG} (${CONV_SIZE_MB} MiB)..."
        dd if=/dev/zero of="${CONV_IMG}" bs=1M count=0 seek="${CONV_SIZE_MB}" 2>/dev/null || \
            truncate -s "${CONV_SIZE_MB}M" "${CONV_IMG}"
    else
        echo "Conventional NSID 1 image already exists: ${CONV_IMG}"
    fi

    if [[ ! -f "${ZNS_IMG}" ]]; then
        echo "Creating Zoned Namespace / ZNS (NSID 2): ${ZNS_IMG} (${ZNS_SIZE_MB} MiB)..."
        dd if=/dev/zero of="${ZNS_IMG}" bs=1M count=0 seek="${ZNS_SIZE_MB}" 2>/dev/null || \
            truncate -s "${ZNS_SIZE_MB}M" "${ZNS_IMG}"
    else
        echo "ZNS NSID 2 image already exists: ${ZNS_IMG}"
    fi
    echo "Backing images ready in ${IMAGE_DIR}."
}

MODE="dry-run"
KERNEL_PATH=""
INITRD_PATH=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --dry-run)
            MODE="dry-run"
            shift
            ;;
        --create-disks)
            MODE="create-disks"
            shift
            ;;
        --run)
            MODE="run"
            shift
            ;;
        --kernel)
            KERNEL_PATH="$2"
            shift 2
            ;;
        --initrd)
            INITRD_PATH="$2"
            shift 2
            ;;
        --help|-h)
            print_usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1"
            print_usage
            exit 1
            ;;
    esac
done

create_disks

if [[ "${MODE}" == "create-disks" ]]; then
    exit 0
fi

# Detect architecture & QEMU binary
ARCH="$(uname -m)"
QEMU_BIN="qemu-system-${ARCH}"

if ! command -v "${QEMU_BIN}" &>/dev/null; then
    if command -v qemu-system-x86_64 &>/dev/null; then
        QEMU_BIN="qemu-system-x86_64"
    elif command -v qemu-system-aarch64 &>/dev/null; then
        QEMU_BIN="qemu-system-aarch64"
    fi
fi

# Construct QEMU Virtual NVMe command arguments
# 1. NVM Subsystem (TP 4048 / NVMe 2.0 multi-namespace)
# 2. NVMe PCI Controller attached to subsys
# 3. Namespace 1: Conventional Block device (4KB sector size)
# 4. Namespace 2: Zoned Namespace (ZNS) with 64MB zone size, max 4 open, max 8 active
QEMU_NVME_ARGS=(
    "-drive" "file=${CONV_IMG},if=none,id=drv_ns1,format=raw"
    "-drive" "file=${ZNS_IMG},if=none,id=drv_zns,format=raw"
    "-device" "nvme-subsys,id=bf_subsys0,nqn=nqn.2026-09.io.blockforge:subsys0"
    "-device" "nvme,serial=BF-NVME-2026,id=nvme0,subsys=bf_subsys0,max_ioqpairs=64"
    "-device" "nvme-ns,drive=drv_ns1,nsid=1,logical_block_size=4096,physical_block_size=4096"
    "-device" "nvme-ns,drive=drv_zns,nsid=2,logical_block_size=4096,physical_block_size=4096,zoned=true,zoned.zone_size=64M,zoned.zone_capacity=64M,zoned.max_active=8,zoned.max_open=4"
)

echo "================================================================================"
echo "  BLOCKFORGE QEMU VIRTUAL NVME CONFIGURATION"
echo "================================================================================"
echo "  Target Architecture : ${ARCH}"
echo "  QEMU Binary         : ${QEMU_BIN}"
echo "  Conventional NS 1   : ${CONV_IMG} (64 MiB, 4 KiB LBAs)"
echo "  Zoned NS 2 (ZNS)    : ${ZNS_IMG} (256 MiB, 64 MiB Zone Size, 4 Open / 8 Active)"
echo "  PCI Device Topology : -device nvme-subsys -> -device nvme -> -device nvme-ns x2"
echo "================================================================================"

echo ""
echo "Constructed QEMU Launch Command:"
echo "--------------------------------------------------------------------------------"
echo "${QEMU_BIN} -m 2G -smp 4 \\"
if [[ -n "${KERNEL_PATH}" ]]; then
    echo "  -kernel ${KERNEL_PATH} -append \"console=ttyS0 root=/dev/ram0\" \\"
fi
if [[ -n "${INITRD_PATH}" ]]; then
    echo "  -initrd ${INITRD_PATH} \\"
fi
for arg in "${QEMU_NVME_ARGS[@]}"; do
    echo "  ${arg} \\"
done
echo "  -nographic"
echo "--------------------------------------------------------------------------------"

if [[ "${MODE}" == "dry-run" ]]; then
    echo ""
    echo ">>> Dry-run complete. Both backing sparse images are formatted."
    echo ">>> To test virtual NVMe directly without hypervisor, run BlockForge's emulator:"
    echo ">>>   ./bin/bf_nvme_emu status"
    echo ">>>   ./bin/bf_nvme_emu zone report"
    exit 0
fi

if ! command -v "${QEMU_BIN}" &>/dev/null; then
    echo "Error: ${QEMU_BIN} not found on system PATH. Install via apt-get or brew."
    exit 1
fi

if [[ -z "${KERNEL_PATH}" ]]; then
    echo "Error: Launching requires a kernel path (--kernel <bzImage>)."
    exit 1
fi

echo "Launching QEMU virtual NVMe guest..."
exec "${QEMU_BIN}" -m 2G -smp 4 \
    -kernel "${KERNEL_PATH}" \
    ${INITRD_PATH:+-initrd "${INITRD_PATH}"} \
    -append "console=ttyS0 earlyprintk=serial" \
    "${QEMU_NVME_ARGS[@]}" \
    -nographic
