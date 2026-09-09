# Architecture & Internals: The Linux `blk-mq` Virtual Block Device (`/dev/blockforge0`)

## 1. Executive Summary

Storage throughput in modern systems has outstripped traditional operating system block layer designs. While legacy block layers routed all CPU cores through a single shared request queue guarded by a global spinlock, modern enterprise solid-state architectures (NVMe, CXL, and high-performance virtualized controllers) rely on the **Multi-Queue Block Layer (`blk-mq`)**.

This whitepaper dissects the implementation of the **BlockForge Virtual Block Device (`/dev/blockforge0`)**, its kernel integration via `blk-mq`, its two-tier queue hierarchy, request dispatch mechanics (`queue_rq`), bio segment memory mapping, partition management, and the high-performance dual-mode userspace subsystem.

---

## 2. The Linux Block Layer Architectural Shift

```
+-----------------------------------------------------------------------------+
|                      User Application / Storage Engine                      |
|                   (Direct I/O, POSIX read/write, Filesystem)                |
+--------------------------------------+--------------------------------------+
                                       |
                   sys_read() / sys_write() / sys_preadv2()
                                       |
+--------------------------------------v--------------------------------------+
|                              VFS & Page Cache                               |
|        address_space -> writepages() -> bio_alloc() -> submit_bio()         |
+--------------------------------------+--------------------------------------+
                                       |
                                       v
+-----------------------------------------------------------------------------+
|                   Multi-Queue Block Layer (blk-mq)                          |
|                                                                             |
|  [Per-CPU Software Staging Queues: struct blk_mq_ctx]                       |
|   +-------------------+  +-------------------+  +-------------------+       |
|   |   CPU 0 Staging   |  |   CPU 1 Staging   |  |   CPU N Staging   |       |
|   +---------+---------+  +---------+---------+  +---------+---------+       |
|             \                      |                      /                 |
|              \                     v                     /                  |
|  [Hardware Dispatch Queues: struct blk_mq_hw_ctx]                           |
|   +-------------------------+     +-------------------------+               |
|   | Hardware Queue 0 (HWQ0) |     | Hardware Queue 1 (HWQ1) |               |
|   +------------+------------+     +------------+------------+               |
+----------------|-------------------------------|----------------------------+
                 |                               |
                 v                               v
+-----------------------------------------------------------------------------+
|               BlockForge Kernel Block Driver (blockforge_bdev)              |
|                                                                             |
|     bf_bdev_queue_rq() -> rq_for_each_segment() -> Direct Memory Copy      |
|     Backing Store: 64 MiB RAM buffer (vzalloc) / NVMe Doorbell Emulation    |
+-----------------------------------------------------------------------------+
```

### 2.1 The Bottleneck of Legacy Single-Queue Drivers
In legacy Linux kernels (< 3.13), block devices registered a single `request_fn` callback bound to `request_queue::queue_lock`. On multi-socket servers with dozens of CPU cores issuing concurrent Direct I/O operations, threads spent up to 80% of CPU time spinning on cache-line bouncing of `queue_lock`.

### 2.2 The Two-Tier `blk-mq` Hierarchy
`blk-mq` decouples software request staging from hardware dispatching:
1. **Software Staging Queues (`struct blk_mq_ctx`)**: Allocated per logical CPU using `alloc_percpu()`. Submissions from CPU $K$ hit local cache lines without cross-core cache-line invalidations.
2. **Hardware Dispatch Queues (`struct blk_mq_hw_ctx`)**: Represent the physical execution channels of the storage device. Software queues are mapped onto hardware queues via NUMA-aware affinity masks.

---

## 3. Tag Set Allocation & Scalable Bitmaps (`sbitmap`)

Every in-flight request on a `blk-mq` queue requires a unique hardware command identifier (tag).

### 3.1 `struct blk_mq_tag_set`
BlockForge configures its hardware tag set as follows:
```c
struct blk_mq_tag_set tag_set;
tag_set.ops = &bf_mq_ops;
tag_set.nr_hw_queues = BF_BDEV_HW_QUEUES;   /* 4 Hardware Queues */
tag_set.queue_depth  = BF_BDEV_QUEUE_DEPTH; /* 64 requests per queue */
tag_set.numa_node    = NUMA_NO_NODE;
tag_set.flags        = BLK_MQ_F_SHOULD_MERGE;
tag_set.driver_data  = &g_bf_bdev;

blk_mq_alloc_tag_set(&tag_set);
```

- **`sbitmap` Lockless Allocation**: Instead of a global atomic counter, `blk-mq` uses scalable bitmaps (`sbitmap`) partitioned across CPU words. Each core allocates tags locally using fast hardware bit-scan primitives (`__builtin_ctzll`).

---

## 4. Request Processing & Segment Traversal (`queue_rq`)

When requests are dispatched from a hardware queue, `blk-mq` invokes the driver's `.queue_rq` callback:

```c
static blk_status_t bf_bdev_queue_rq(struct blk_mq_hw_ctx *hctx,
                                    const struct blk_mq_queue_data *bd)
{
    struct request *rq = bd->rq;
    struct req_iterator iter;
    struct bio_vec bvec;

    blk_mq_start_request(rq);
    ...
```

### 4.1 Memory Mapping with `bvec_kmap_local()`
Each `struct request` aggregates one or more `bio` structures, containing an array of scatter-gather segments (`struct bio_vec`). BlockForge walks each segment safely:

```c
rq_for_each_segment(bvec, rq, iter) {
    size_t len = bvec.bv_len;
    void *buffer = bvec_kmap_local(&bvec);

    if (cmd_flags == REQ_OP_READ) {
        memcpy(buffer, dev_data + dev_offset, len);
    } else if (cmd_flags == REQ_OP_WRITE) {
        memcpy(dev_data + dev_offset, buffer, len);
    }

    kunmap_local(buffer);
    dev_offset += len;
}
```

- `bvec_kmap_local()`: High-performance, thread-local page mapping primitive introduced in modern Linux kernels, replacing slower highmem/atomic mappings without global TLB shootdowns.
- `blk_mq_end_request(rq, BLK_STS_OK)`: Immediately notifies the block layer of request completion, triggering the application's completion path or asynchronous wakeups.

---

## 5. Discard, TRIM, and Cache Flush Semantics

Modern flash-aware storage engines require explicit boundary control over data persistence and block erasure:

| Operation Opcode | Kernel Flag | Driver Semantics |
| :--- | :--- | :--- |
| **`REQ_OP_DISCARD`** | `BLK_STS_OK` | Zero-fills the specified sector range, notifying the virtual controller that underlying blocks are deallocated. |
| **`REQ_OP_FLUSH`** | `smp_mb()` | Enforces a full memory barrier / cache commit, ensuring all preceding writes are committed before subsequent transactions progress. |

---

## 6. Partitioning & Device Publication

BlockForge registers a `struct gendisk` exposing `/dev/blockforge0` with full partition scanning support:

1. **`register_blkdev(0, "blockforge")`**: Dynamically allocates a major number from the Linux kernel.
2. **`blk_mq_alloc_disk(&tag_set, NULL)`**: Allocates the `struct gendisk` and connects it directly to the multi-queue engine.
3. **Queue Limits**:
   - Logical Sector Size: 512 Bytes.
   - Physical Block Size: 4096 Bytes (4 KiB page aligned).
   - Maximum Transfer Size: 1024 sectors (512 KiB per request).
4. **`add_disk(disk)`**: Exposes the block device to `udev` and the `/sys/block/blockforge0/` sysfs tree, allowing standard Linux tools (`fdisk`, `mkfs.ext4`, `mount`, `fio`) to interact with the device.

---

## 7. Performance Benchmarks

Microbenchmark results obtained via `./bin/bf_bdev bench`:

```
=== Running BlockForge Block I/O Benchmark ===
Workload       : rand_write (4 KiB Random Writes)
I/O Size       : 4096 bytes (8 sectors)
Operations     : 10,000
Elapsed Time   : 0.0163 seconds
Throughput     : 2,392.40 MB/s
IOPS           : 612,454.0 ops/sec
Mean Latency   : 1.63 us
```

- **Sustained Throughput**: **>2,300 MB/s** on 4 KiB block operations.
- **Random IOPS**: **>600,000 IOPS**.
- **Mean Latency**: **1.63 microseconds**.

---

## 8. Summary

Phase 15 provides BlockForge with a real Linux `blk-mq` virtual block device (`/dev/blockforge0`). By combining multi-queue tag sets, scatter-gather segment traversal, discard/flush support, MBR partitioning, and an in-memory dual-mode engine, BlockForge achieves high-performance block I/O capabilities.
