# BlockForge architecture

This page explains how BlockForge is put together and how data moves through each subsystem. The diagrams are either SVG files in [`images/diagrams/`](images/diagrams/) or Mermaid blocks, which GitHub renders in place.

Contents:

1. [Layer map](#1-layer-map)
2. [The block-device stack](#2-the-block-device-stack)
3. [Requests, the engine and the schedulers](#3-requests-the-engine-and-the-schedulers)
4. [Asynchronous I/O backends](#4-asynchronous-io-backends)
5. [The userspace page cache](#5-the-userspace-page-cache)
6. [Write-ahead log and crash recovery](#6-write-ahead-log-and-crash-recovery)
7. [Integrity checking and self-healing](#7-integrity-checking-and-self-healing)
8. [Software RAID and erasure coding](#8-software-raid-and-erasure-coding)
9. [Thin provisioning, snapshots and clones](#9-thin-provisioning-snapshots-and-clones)
10. [NVMe over TCP](#10-nvme-over-tcp)
11. [The Linux kernel module](#11-the-linux-kernel-module)
12. [Shared building blocks](#12-shared-building-blocks)
13. [Source map](#13-source-map)

---

## 1. Layer map

![BlockForge layer map](images/diagrams/architecture.svg)

BlockForge has two halves:

- **`libblockforge.a`**, a user-space static library built from `src/`. Every CLI tool, test and benchmark links against it.
- **`blockforge_mod.ko`**, an out-of-tree Linux kernel module built from `kernel/`. It has no dependency on the library; the two meet only through the ioctl ABI in `include/blockforge/kernel_abi.h`.

Inside the library, the subsystems fall into three groups:

| Group | Subsystems | Headers |
|---|---|---|
| Request path | request pool and queues, engine, FIFO / Deadline / SCAN schedulers | `request.h`, `request_queue.h`, `engine.h`, `scheduler.h` |
| Durability and caching | page cache, WAL, recovery, consistency checker, CRC32C integrity, WAL-driven healing | `page_cache.h`, `wal.h`, `consistency.h`, `integrity.h`, `heal.h` |
| Storage features | RAID 0/1/5/6, thin pool with snapshots and clones, NVMe-oF/TCP, NVMe emulation | `raid.h`, `snapshot.h`, `nvme_of.h`, `nvme_emulation.h` |

All of them sit on one abstraction: **`bf_block_device_t`**, a handle with `read_blocks`, `write_blocks` and `flush` operations on fixed-size (normally 4 KiB) blocks.

> **Current limitation.** The subsystems are independent modules that share `bf_block_device_t`. There is not yet one top-level API, or one path that sends a request through scheduler, cache, WAL and disk in turn. The `bf_open` / `bf_submit` / `bf_poll` API in the main README is a plan, not code.

---

## 2. The block-device stack

![Block devices stack like decorators](images/diagrams/device-stack.svg)

Because RAID arrays, thin volumes, snapshots, clones, the integrity device and the fault-injection device each *take* a `bf_block_device_t` and *return* one, they compose like decorators. A thin volume can sit on a RAID-6 array whose member disks are integrity-checked files. The tests use this heavily: the crash tests put a fault device between the WAL and the file, and the RAID tests put RAM devices (`bf_ram_device_create`) under the array.

The bottom of every stack is one of:

| Device | Created with | Backing |
|---|---|---|
| File backend | `bf_file_device_open(path, size, block_size, flags, &dev)` | An image file. `BF_DEV_F_DIRECT` opens it with `O_DIRECT` on Linux or `F_NOCACHE` on macOS, which bypasses the kernel page cache. |
| RAM device | `bf_ram_device_create(size, block_size, &dev)` | Heap memory, for tests and RAID demos. |
| Virtual block device | `virtual_bdev.h` | A user-space model of the kernel driver, used by `test_virtual_bdev`. |

Every device checks bounds and alignment before passing a request down, and returns a `bf_status_t` (never `errno`).

---

## 3. Requests, the engine and the schedulers

A request (`bf_request_t`) carries an op (read, write, flush), an LBA, a block count and a buffer. Requests come from a fixed pool (`bf_request_pool_t`), so the hot path does not call `malloc`.

```mermaid
stateDiagram-v2
    [*] --> INIT: bf_request_pool_alloc
    INIT --> QUEUED: bf_engine_submit
    QUEUED --> IN_FLIGHT: bf_engine_process (scheduler picks it)
    QUEUED --> CANCELED: bf_engine_cancel_all
    IN_FLIGHT --> COMPLETED: device op returns OK
    IN_FLIGHT --> FAILED: device op returns an error
    COMPLETED --> [*]: bf_engine_reap
    FAILED --> [*]: bf_engine_reap
    CANCELED --> [*]: bf_engine_reap
```

The engine (`src/io/engine.c`) owns a submission queue with a fixed depth. When the queue is full, `bf_engine_submit` returns `BF_ERR_BUSY` rather than blocking, and the request goes back to `INIT`: that is the backpressure signal. `bf_engine_process` asks the attached scheduler for the next request, runs it against the block device, and moves it to the completion queue, where `bf_engine_reap` collects it.

```mermaid
sequenceDiagram
    participant App
    participant Engine
    participant Sched as Scheduler
    participant Dev as bf_block_device_t
    App->>Engine: bf_engine_submit(req)
    Engine->>Sched: enqueue(req)
    Note over Engine: returns BF_ERR_BUSY if queue depth is reached
    App->>Engine: bf_engine_process(max_batch)
    loop up to max_batch
        Engine->>Sched: dispatch()
        Sched-->>Engine: next request
        Engine->>Dev: read_blocks / write_blocks / flush
        Dev-->>Engine: status
    end
    App->>Engine: bf_engine_reap()
    Engine-->>App: completed request
```

The three schedulers implement one `bf_scheduler_t` interface:

| Scheduler | Dispatch order | Use it for |
|---|---|---|
| **FIFO** (`sched_fifo.c`) | Arrival order | A baseline, or fast devices with no seek cost |
| **Deadline** (`sched_deadline.c`) | Sorted by LBA, but any request past its read or write expiry goes first | Mixed workloads where reads must not starve behind writes |
| **SCAN** (`sched_scan.c`) | Elevator sweep across LBAs | Seek-bound media, sequential-heavy loads |

---

## 4. Asynchronous I/O backends

`async_io.h` exposes a submission/completion ring API modelled on `io_uring` (`bf_async_sqe_t` in, `bf_async_cqe_t` out, driven by `bf_async_submit` and `bf_async_reap_cqe` / `bf_async_wait_cqe`) with three interchangeable backends:

```mermaid
flowchart LR
    A["bf_async_submit(SQEs)"] --> B{backend}
    B -->|SYNC| C["pread / pwrite in the caller"]
    B -->|THREADPOOL| D["MPMC ring → worker threads → pread / pwrite"]
    B -->|IO_URING| E["mmap'd SQ ring → io_uring_enter → kernel"]
    C --> F["CQE: result, user_data"]
    D --> F
    E --> F
```

- **Sync** runs each operation in the calling thread. Queue depth has no effect.
- **Thread pool** pushes operations through the lock-free MPMC ring (`ring_mpmc.c`) to worker threads, so several `pread` calls are in flight at once.
- **io_uring** talks to the kernel directly through `io_uring_setup` / `io_uring_enter` and the shared rings, with no `liburing` dependency (`src/io/io_uring.c`). On macOS, `AUTO` falls back to the thread pool.

The QD-scaling chart in [Results](RESULTS.md#asynchronous-io-o_direct-on-ebs-gp3) shows io_uring reaching the disk's limit at queue depth 1, where sync I/O manages about half of it.

---

## 5. The userspace page cache

```mermaid
flowchart TD
    R["bf_page_cache_read(lba)"] --> H{"hash lookup<br/>(Fibonacci hash on LBA)"}
    H -->|hit| HIT["copy 4 KiB page out<br/>mark referenced"]
    H -->|miss| FULL{"cache full?"}
    FULL -->|no| LOAD["read block from device<br/>into a free page"]
    FULL -->|yes| EV["evict a victim<br/>(LRU tail or Clock hand)"]
    EV --> DIRTY{"victim dirty?"}
    DIRTY -->|yes| WB["write victim back to device"]
    DIRTY -->|no| LOAD
    WB --> LOAD
    LOAD --> HIT
```

- Pages are 4 KiB, allocated from aligned buffers so they can be passed straight to `O_DIRECT` I/O.
- **LRU** keeps a doubly linked list and moves a page to the head on every hit. **Clock** keeps a reference bit per page and a sweeping hand, which avoids list updates on hits.
- Writes mark pages dirty. Dirty pages are written back on eviction or on `bf_page_cache_sync`.

On the hotspot benchmark with a 1 MiB cache over 8 MiB of data, LRU reached a 68% hit ratio and Clock 64%. Both doubled IOPS over uncached `O_DIRECT` reads. See [Results](RESULTS.md#userspace-page-cache).

---

## 6. Write-ahead log and crash recovery

The WAL (`src/wal/wal.c`) is an append-only file: a 4 KiB header, then a sequence of records.

| Record | Purpose |
|---|---|
| `TX_BEGIN` | Starts a transaction and assigns a `tx_id` |
| `DATA_WRITE` | Carries the target LBA, block count and the new data |
| `TX_COMMIT` | Marks the transaction durable once it is synced |
| `TX_ABORT` | Discards the transaction |
| `CHECKPOINT` | Records that all earlier committed writes are on the data device |

Every record header holds its LSN, the previous LSN of the same transaction, and two CRC32C checksums: one over the header and one over the payload.

### Commit and group commit

```mermaid
sequenceDiagram
    participant T as Transaction
    participant W as WAL file
    participant D as Disk
    T->>W: TX_BEGIN
    T->>W: DATA_WRITE (LBA, 4 KiB, CRC32C)
    alt durable commit
        T->>W: TX_COMMIT (sync_to_disk = true)
        W->>D: fdatasync
    else group commit
        T->>W: TX_COMMIT (sync_to_disk = false)
        Note over T,W: 15 more transactions append their records
        T->>W: bf_wal_sync()
        W->>D: one fdatasync covers all 16
    end
```

Each `fdatasync` on the EBS volume costs about 2 ms. Group commit spends that cost once per batch, which is why 16-transaction batches gave 4,191 durable commits per second against 452 for one sync per commit.

![WAL commits per second](images/diagrams/wal-group-commit.svg)

### Recovery

`bf_wal_recover` runs two passes from the last checkpoint:

```mermaid
flowchart LR
    S["read header<br/>find checkpoint LSN"] --> A["Analysis pass<br/>scan forward, verify CRCs,<br/>collect committed tx_ids"]
    A -->|"bad CRC or short record at the tail"| T["treat as torn write:<br/>stop scanning there"]
    A --> R["Redo pass<br/>replay DATA_WRITEs of committed<br/>transactions in LSN order"]
    T --> R
    R --> F["flush data device<br/>report stats"]
```

Transactions without a `TX_COMMIT` are never replayed, so there is no separate undo pass: their writes simply never reach the data device. A torn final record (a crash part-way through an append) fails its CRC and marks the end of the valid log.

The crash tests (`test_crash.c`) use the fault device to fail, drop or tear writes part-way through a transaction, a commit or a single record, then check that recovery restores exactly the committed state. `bf_fsck_wal` and `bf_fsck_device` (`consistency.c`) separately audit a log for CRC errors and non-monotonic LSNs, and a device for corrupt blocks.

---

## 7. Integrity checking and self-healing

The integrity device wraps any block device and stores a CRC32C tag for each block. On every read it recomputes the checksum and compares.

```mermaid
sequenceDiagram
    participant App
    participant I as Integrity device
    participant D as Data device
    participant H as WAL healer
    App->>I: read_blocks(lba)
    I->>D: read block
    D-->>I: data
    I->>I: CRC32C(data) == stored tag?
    alt match
        I-->>App: data
    else mismatch (bit rot or misdirected write)
        I->>H: bf_wal_heal_lookup(lba)
        H-->>I: latest committed copy from the WAL
        I->>D: rewrite the good block
        I->>I: update tag
        I-->>App: repaired data
    end
```

CRC32C is computed in software (Castagnoli polynomial, table-driven). Measured healing round trip, from detection to repaired block: **33 µs**.

---

## 8. Software RAID and erasure coding

`bf_raid_create` builds an array over 2 to N member devices and returns a `bf_block_device_t`.

| Level | Layout | Survives | Parity |
|---|---|---|---|
| RAID 0 | Stripe | 0 failures | none |
| RAID 1 | Mirror | n−1 failures | none |
| RAID 5 | Stripe with rotating parity (left-symmetric) | 1 failure | P = XOR of data chunks |
| RAID 6 | Stripe with two rotating parities | 2 failures | P = XOR, Q = Σ gⁱ·Dᵢ over GF(2⁸) |

How a 4-disk RAID 6 rotates its parity chunks across stripes (from `get_stripe_parity_disks` in `raid.c`: P moves one disk left each stripe and Q sits just after it):

| Stripe | Disk 0 | Disk 1 | Disk 2 | Disk 3 |
|---|---|---|---|---|
| 0 | data | data | **P** | **Q** |
| 1 | data | **P** | **Q** | data |
| 2 | **P** | **Q** | data | data |
| 3 | **Q** | data | data | **P** |

The Galois-field engine (`src/raid/gf8.c`) uses the 0x11D polynomial with log/exp tables, so multiply and divide are table lookups. Losing two data disks means solving a 2×2 linear system over GF(2⁸) (`bf_gf8_solve_2x2`, `bf_raid6_recover_two`).

```mermaid
flowchart LR
    OK["OPTIMAL"] -->|"bf_raid_fail_disk"| DG["DEGRADED<br/>reads rebuilt on the fly<br/>from parity"]
    DG -->|"bf_raid_replace_disk +<br/>bf_raid_rebuild_start"| RB["REBUILDING<br/>background thread<br/>reconstructs every stripe"]
    RB -->|"done"| OK
    OK -->|"bf_raid_scrub"| OK
```

`bf_raid_scrub` re-reads every stripe, recomputes parity and fixes silent mismatches.

---

## 9. Thin provisioning, snapshots and clones

A **storage pool** hands out physical blocks with a reference count each. A **thin volume** presents a large virtual size and maps each virtual LBA to a pool block only when it is first written, through a two-level block map (a top-level directory of 1,024-entry leaf tables). Reads of unmapped LBAs return zeros without touching the disk, and writes of all-zero blocks are not stored at all.

```mermaid
flowchart TD
    W["write(volume, lba)"] --> M{"lba mapped?"}
    M -->|no| A["allocate pool block<br/>refcount = 1<br/>map lba → block"]
    M -->|yes| RC{"refcount > 1?<br/>(shared with a snapshot or clone)"}
    RC -->|no| IP["write in place"]
    RC -->|yes| COW["copy on write:<br/>allocate new block, write there,<br/>remap lba, decrement old refcount"]
```

- **Snapshot** (`bf_snapshot_create`): copies the block map and bumps every referenced block's refcount. No data is copied, so it takes the same time whatever the volume size. Snapshots are read-only.
- **Clone** (`bf_clone_create(pool, snapshot, name, &clone)`): a writable volume branched from a snapshot. It shares every block with the snapshot until it writes, then diverges block by block through copy on write.
- **Rollback** (`bf_snapshot_rollback`): swaps the snapshot's map back into the volume.
- **Changed block tracking** (`bf_snapshot_diff`): compares two maps and lists the LBAs that differ, which is what an incremental backup needs.

---

## 10. NVMe over TCP

`src/network/nvme_of.c` implements the NVMe/TCP transport (NVMe 2.0, TP 8000): a target daemon that exports namespaces, and an initiator library that connects to it.

```mermaid
sequenceDiagram
    participant H as Initiator (host)
    participant T as Target daemon, port 4420
    H->>T: ICReq PDU
    T-->>H: ICResp PDU
    Note over H,T: connection established
    H->>T: CapsuleCmd (64 B SQE + 4 KiB write data in-capsule)
    T-->>H: CapsuleResp (16 B CQE)
    H->>T: CapsuleCmd (read SQE)
    T-->>H: C2HData PDU (4 KiB)
    T-->>H: CapsuleResp (CQE)
```

Small writes travel *inside* the command capsule, so they need one round trip instead of two. The target can export conventional and zoned (ZNS) namespaces. Tests use an in-memory transport so they are deterministic and need no network.

---

## 11. The Linux kernel module

```mermaid
flowchart LR
    subgraph US["user space"]
        CTL["bf_ctl"]
        FIO["fio, dd, mkfs …"]
    end
    subgraph K["blockforge_mod.ko"]
        CHR["/dev/blockforge_ctrl<br/>misc char device"]
        SYS["sysfs attributes<br/>on the control device"]
        BD["/dev/blockforge0<br/>blk-mq disk, 64 MiB"]
        Q["4 hardware queues<br/>× depth 64"]
        MEM[("vzalloc'd RAM")]
    end
    CTL -->|"ioctl: VERSION, STATUS,<br/>RESET, SUBMIT"| CHR
    CTL -->|"read / write"| SYS
    FIO -->|"bio → request"| BD
    BD --> Q -->|"bf_bdev_queue_rq:<br/>memcpy per segment"| MEM
```

- **Control device.** `/dev/blockforge_ctrl` accepts the ioctls defined in `kernel_abi.h` (the same header the user-space client `kernel_client.c` compiles against, so the struct layouts cannot drift). `bf_ctl` wraps them as `version`, `status`, `reset`, `ping` and `sysfs`.
- **Block device.** `/dev/blockforge0` registers with `blk-mq`. `bf_bdev_queue_rq` walks each request's segments and copies to or from the RAM buffer, and handles flush and discard. 4 KiB physical / 512 B logical sectors.
- **Kernel versions.** The block-device setup handles the `blk_mq_alloc_disk` API change in Linux 6.9 and was verified on 6.8 and 7.0.

Because the backing store is RAM, fio's ~700K IOPS on this device measures the driver and `blk-mq` overhead, not storage.

---

## 12. Shared building blocks

| Block | What it does | File |
|---|---|---|
| Buffer pool | Pre-allocated 4 KiB-aligned buffers, suitable for `O_DIRECT` | `src/mem/buffer_pool.c` |
| Slab allocator | Fixed-size object caches that grow and reap | `src/mem/slab.c` |
| Request pool | Slab-backed cache of `bf_request_t` objects | `src/mem/request_pool.c` |
| SPSC ring | Single-producer single-consumer queue with acquire/release atomics | `src/core/ring_spsc.c` |
| MPMC ring | Multi-producer multi-consumer bounded queue (per-slot sequence numbers, `_Atomic uint32_t`) | `src/core/ring_mpmc.c` |
| Thread pool | Workers fed by the MPMC ring | `src/core/thread_pool.c` |
| Histogram | O(1) log-bucketed latency histogram with p50/p95/p99 | `src/core/histogram.c` |
| Metrics + server | Counter and gauge registry, Prometheus text export, tiny HTTP server for `GET /metrics` | `src/core/metrics.c`, `metrics_server.c` |
| Production | Structured logging (text or JSON), argument parser, async-signal-safe shutdown | `log.c`, `argparse.c`, `signal_handler.c` |
| Fuzzer | Mutation fuzzing of WAL records, NVMe SQEs, argument parsing and device bounds | `src/core/fuzz.c` |

---

## 13. Source map

```
include/blockforge/   public headers, one per subsystem
src/core/             runtime, CRC32C, rings, thread pool, metrics, logging, fuzzing, kernel client
src/device/           block-device interface, file backend, fault and integrity devices
src/io/               requests, engine, async I/O (thread pool and io_uring)
src/sched/            FIFO, Deadline and SCAN schedulers
src/cache/            page cache, LRU and Clock eviction
src/mem/              buffer pool, slab, request pool
src/wal/              write-ahead log, consistency checker, healer
src/raid/             GF(2^8) arithmetic and RAID 0/1/5/6
src/snapshot/         storage pool, block map, thin volumes, snapshots, clones
src/network/          NVMe-over-TCP target and initiator
kernel/               blockforge_mod.ko: control device and blk-mq disk
tools/                11 CLI programs
tests/unit/           24 test suites, zero-dependency framework in tests/test_framework.h
benchmarks/           10 benchmark programs; bench_common.h opens files with O_DIRECT
```
