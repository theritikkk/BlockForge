# Linux Kernel Module & User/Kernel Communication Architecture

## 1. Executive Summary

Storage engines operating at ultra-low latency require precise, deterministic control over underlying operating system and hardware resources. While userspace POSIX I/O models (`read`, `write`, `preadv2`, Direct I/O) suffice for standard data path transfers, specialized capabilities—such as hardware queue steering, kernel-bypass ring registrations, low-level NVMe admin command passthrough, and zero-copy page pinning—require an interface into kernel space.

This document details the architecture of the **BlockForge Linux Kernel Module (`blockforge_mod.ko`)**, its character device control node (`/dev/blockforge_ctrl`), its sysfs telemetry export tree (`/sys/class/blockforge/`), its strict 64-bit binary IOCTL ABI, and the dual-mode userspace client architecture that guarantees 100% testability and verification across both native Linux host kernels and cross-platform development environments.

---

## 2. Character Device Subsystem Architecture

In the Linux kernel, devices are abstracted as either block devices, network interfaces, or character devices. For control, configuration, and telemetry, a **character device** provides direct, unbuffered, stream-oriented access through standard VFS system calls (`open`, `close`, `ioctl`, `read`, `write`, `mmap`).

```
+-------------------------------------------------------------------+
|                     Userspace Application                         |
|   (BlockForge Client Library, bf_ctl CLI, Storage Engine Node)     |
+---------------------------------+---------------------------------+
                                  |
               open("/dev/blockforge_ctrl", O_RDWR)
               ioctl(fd, BF_IOCTL_*, &arg)
                                  |
+---------------------------------v---------------------------------+
|                       VFS Syscall Layer                           |
|       sys_open() -> chrdev_open() -> sys_ioctl()                  |
+---------------------------------+---------------------------------+
                                  |
                                  v
+-------------------------------------------------------------------+
|               BlockForge Kernel Module (blockforge_mod.ko)        |
|                                                                   |
|   +-------------------+    +-------------------+                  |
|   |   struct cdev     |    |   file_operations |                  |
|   | (chrdev dispatch) |    |  .open, .release  |                  |
|   +-------------------+    |  .unlocked_ioctl  |                  |
|                            +---------+---------+                  |
|                                      |                            |
|             +------------------------+------------------------+   |
|             |                        |                        |   |
|             v                        v                        v   |
|   BF_IOCTL_GET_VERSION      BF_IOCTL_SUBMIT_CMD     Sysfs Tree    |
|   BF_IOCTL_GET_STATUS       BF_IOCTL_RESET_STATS   /sys/class/    |
|   BF_IOCTL_REGISTER_RING                            blockforge/   |
+-------------------------------------------------------------------+
```

### 2.1 Character Device Dynamic Number Allocation

Linux character devices are identified by a major number (identifying the driver) and a minor number (identifying the specific device instance). Rather than relying on legacy statically reserved major numbers, BlockForge utilizes dynamic region allocation:

```c
dev_t dev_num;
int ret = alloc_chrdev_region(&dev_num, 0, BF_MAX_DEVICES, BF_CHRDEV_NAME);
```

- `alloc_chrdev_region()` allocates an unused major number dynamically from the kernel's character device registry.
- `cdev_init(&g_bf_dev.cdev, &bf_fops)` initializes the kernel `struct cdev` and binds it to BlockForge's `file_operations` dispatch table.
- `cdev_add(&g_bf_dev.cdev, dev_num, BF_MAX_DEVICES)` commits the character device to the kernel, making it live for lookup.

### 2.2 Device Class and Automatic Device Node Population (udev)

To avoid requiring manual `mknod /dev/blockforge_ctrl c <major> <minor>` invocations, BlockForge exports its device to the Linux device model:

1. **`class_create(BF_SYSFS_CLASS_NAME)`**: Creates `/sys/class/blockforge/`.
   - *Kernel Portability Note*: In Linux 6.4+, `class_create` was refactored to accept only the class name `class_create(name)`, removing the legacy `THIS_MODULE` argument `class_create(THIS_MODULE, name)`. BlockForge leverages compile-time version branching (`LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)`) to ensure native compatibility across both LTS (5.15, 6.1) and cutting-edge kernels (6.4+).
2. **`device_create(class, NULL, dev_num, NULL, "blockforge_ctrl")`**: Creates `/sys/class/blockforge/blockforge_ctrl/` and emits a `uevent` netlink message.
3. The system `udevd` daemon receives the uevent and automatically generates `/dev/blockforge_ctrl` with proper major/minor numbers.

---

## 3. Strict Binary IOCTL ABI Design

`ioctl` (Input/Output Control) allows user applications to communicate structured command packets to device drivers. However, naive IOCTL implementations often suffer from architecture mismatches, 32/64-bit alignment divergences, structure padding holes, and information disclosure vulnerabilities.

### 3.1 Macro Encoding Standard (`<linux/ioctl.h>`)

Every BlockForge IOCTL number is constructed using standard Linux ioctl direction and size macros:

$$\text{IOCTL Code} = (\text{dir} \ll 30) \mid (\text{size} \ll 16) \mid (\text{magic} \ll 8) \mid \text{nr}$$

| Field | Width | Description | BlockForge Value |
| :--- | :--- | :--- | :--- |
| **Direction** | 2 bits | `_IO` (none), `_IOR` (read), `_IOW` (write), `_IOWR` (read/write) | Explicitly typed |
| **Size** | 14 bits | Size of payload structure in bytes (`sizeof(T)`) | Auto-encoded |
| **Magic** | 8 bits | Driver subsystem identifier character | `'B'` (`0x42`) |
| **Number** | 8 bits | Sequential opcode identifier | `1` through `5` |

```c
#define BF_IOCTL_MAGIC          'B'

#define BF_IOCTL_GET_VERSION    _IOR(BF_IOCTL_MAGIC, 1, bf_ioctl_version_t)
#define BF_IOCTL_GET_STATUS     _IOR(BF_IOCTL_MAGIC, 2, bf_ioctl_status_t)
#define BF_IOCTL_RESET_STATS    _IO(BF_IOCTL_MAGIC, 3)
#define BF_IOCTL_SUBMIT_CMD     _IOWR(BF_IOCTL_MAGIC, 4, bf_ioctl_cmd_t)
#define BF_IOCTL_REGISTER_RING  _IOW(BF_IOCTL_MAGIC, 5, bf_ioctl_ring_cfg_t)
```

### 3.2 Structure Padding & Alignment Hardening

To prevent architecture-dependent structure padding (which breaks cross-compilation and 32-bit compat layers), all IOCTL structures adhere to three invariant rules:
1. All scalar fields use explicit-width types (`uint32_t`, `uint64_t`, `int32_t`).
2. 64-bit fields are aligned to 8-byte boundaries.
3. Explicit `reserved` fields fill any potential padding alignment gaps.

```c
typedef struct bf_ioctl_cmd {
    uint32_t cmd_type;          /* 4 bytes (offset 0) */
    uint32_t flags;             /* 4 bytes (offset 4) */
    uint64_t lba;               /* 8 bytes (offset 8) */
    uint32_t num_blocks;        /* 4 bytes (offset 16) */
    uint32_t block_size;        /* 4 bytes (offset 20) */
    uint64_t user_buffer;       /* 8 bytes (offset 24) */
    int32_t  status;            /* 4 bytes (offset 32) */
    uint32_t reserved;          /* 4 bytes (offset 36) - explicit alignment pad */
    uint64_t latency_ns;        /* 8 bytes (offset 40) */
} bf_ioctl_cmd_t;               /* Total: exactly 48 bytes */
```

Compile-time verification is enforced in both userspace and kernel space using `_Static_assert`:
```c
_Static_assert(sizeof(bf_ioctl_version_t) == 56, "bf_ioctl_version_t size mismatch");
_Static_assert(sizeof(bf_ioctl_status_t) == 48, "bf_ioctl_status_t size mismatch");
_Static_assert(sizeof(bf_ioctl_cmd_t) == 48, "bf_ioctl_cmd_t size mismatch");
_Static_assert(sizeof(bf_ioctl_ring_cfg_t) == 24, "bf_ioctl_ring_cfg_t size mismatch");
```

---

## 4. User/Kernel Memory Safety & Security

Directly dereferencing userspace pointers inside the Linux kernel is a catastrophic security vulnerability:
- Userspace memory may be paged out or not mapped, triggering kernel page faults.
- Userspace pointers may point into kernel memory (SMAP / SMEP violation or Meltdown-style exploits).
- Userspace threads running on other cores can mutate memory while the kernel inspects it (Time-Of-Check to Time-Of-Use / TOCTOU race conditions).

### 4.1 Safe Memory Transfer via `copy_from_user` / `copy_to_user`

BlockForge strictly isolates userspace pointers using kernel copy primitives:

```c
bf_ioctl_cmd_t req;
if (copy_from_user(&req, user_arg, sizeof(req))) {
    return -EFAULT;
}
```

1. **`copy_from_user()`**:
   - Performs page table validation and MMU access checks via `access_ok()`.
   - Transfers data into a private kernel-stack copy `req`.
   - Handles page faults safely via the kernel exception fixup table, returning `-EFAULT` without panicking if the userspace address is invalid.
2. **Deterministic Processing**:
   - The kernel validates and executes on the private stack copy `req`.
   - Mutation by concurrent userspace threads does not affect kernel state.
3. **`copy_to_user()`**:
   - Zeroes the structure before populating output fields (`latency_ns`, `status`) to avoid leaking uninitialized kernel stack data into userspace.
   - Writes the completed structure back to the userspace buffer.

---

## 5. Sysfs Diagnostics & Telemetry Subsystem

While `ioctl` handles transactional control commands, `/sys` (sysfs) provides standard, shell-scriptable, non-intrusive monitoring. BlockForge registers a standard attribute group under `/sys/class/blockforge/blockforge_ctrl/`:

| Attribute | Mode | Format | Description |
| :--- | :--- | :--- | :--- |
| **`version`** | `RO` (`0444`) | Text string | Driver version and ABI level (e.g. `1.0.0 (ABI rev 1)`) |
| **`status`** | `RO` (`0444`) | Text string | Driver operational state (`idle`, `active`, `error`) |
| **`commands_total`** | `RO` (`0444`) | Decimal integer | Monotonic count of total storage commands processed |
| **`debug_level`** | `RW` (`0644`) | Decimal integer | Dynamic kernel logging verbosity (`0` = quiet, `1+` = verbose) |

Sysfs callbacks are implemented using standard `DEVICE_ATTR_RO` and `DEVICE_ATTR_RW` macros:
```c
static ssize_t debug_level_store(struct device *dev, struct device_attribute *attr,
                                 const char *buf, size_t count)
{
    unsigned int val;
    int ret = kstrtouint(buf, 10, &val);
    if (ret < 0) return ret;

    mutex_lock(&g_bf_dev.lock);
    g_bf_dev.debug_level = val;
    mutex_unlock(&g_bf_dev.lock);

    return (ssize_t)count;
}
```

---

## 6. Dual-Mode User/Kernel Architecture

To enable rapid local development, Continuous Integration (CI), and exhaustive sanitizer verification (AddressSanitizer, UndefinedBehaviorSanitizer, ThreadSanitizer) on systems without a running Linux kernel module (such as macOS developer workstations or unprivileged Docker containers), the `bf_kernel_client` library implements a **transparent dual-mode architecture**:

```
                  +--------------------------------+
                  |    bf_kernel_client_open()     |
                  +---------------+----------------+
                                  |
                   Does /dev/blockforge_ctrl exist?
                                  |
                 +----------------+----------------+
                 | YES                             | NO
                 v                                 v
   +---------------------------+     +---------------------------+
   |   LIVE KERNEL BACKEND     |     |   EMULATION BACKEND       |
   |   - Native open()         |     |   - In-memory state mach. |
   |   - Native ioctl()        |     |   - Multi-client mutex    |
   |   - Real /sys filesystem  |     |   - Synthetic latency     |
   |   - Kernel dmesg logs     |     |   - Virtual sysfs model   |
   |   - Target: Linux Host    |     |   - Sanitizer verifiable  |
   +---------------------------+     +---------------------------+
```

### 6.1 State Machine Equivalence

The in-memory kernel emulation layer models the identical behavior of `blockforge_mod.ko`:
- Multiple clients opening the emulation layer concurrently share a synchronized global state machine (`g_emu`) protected by a `pthread_mutex`.
- Operational state transitions automatically: `UNINIT -> IDLE -> ACTIVE (active_clients > 0) -> IDLE (active_clients == 0)`.
- Command processing increments total commands and throughput bytes with nanosecond-resolution monotonic timestamp tracking.
- Sysfs attribute read and write operations enforce read-only protection on `version`, `status`, and `commands_total`, while allowing dynamic modification of `debug_level`.

---

## 7. Operational Workflow & Command Reference

### 7.1 Module Lifecycle Management

The `scripts/manage_kmod.sh` automation script controls driver lifecycle:
```bash
# Compile the out-of-tree kernel module against host headers
./scripts/manage_kmod.sh build

# Load module and configure device permissions
./scripts/manage_kmod.sh load

# Inspect module status, devnode, sysfs, and kernel ring buffer
./scripts/manage_kmod.sh status

# Unload module cleanly
./scripts/manage_kmod.sh unload
```

### 7.2 CLI Control & Telemetry (`bin/bf_ctl`)

```bash
# Display driver version, capabilities, and active mode
./bin/bf_ctl version

# Query real-time status and throughput telemetry
./bin/bf_ctl status

# Dispatch high-resolution kernel ping probe
./bin/bf_ctl ping

# Read and display all sysfs attributes
./bin/bf_ctl sysfs

# Dynamically adjust kernel debug logging verbosity
./bin/bf_ctl sysfs set debug_level 2
```

---

## 8. Summary

The BlockForge Linux Kernel Module and character device subsystem establish a clean, hardened, zero-copy control plane for advanced storage operations. By pairing a strict, padded 64-bit IOCTL ABI with dynamic sysfs attributes and a dual-mode userspace client library, BlockForge achieves both production-grade Linux kernel integration and complete cross-platform testability.
