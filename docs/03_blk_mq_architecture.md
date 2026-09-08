# Architectural Dissection: The Multi-Queue Block Layer (`blk-mq`)

## 1. Executive Summary & Historical Context

The Linux block layer underwent its most fundamental architectural redesign with the introduction of `blk-mq` (Multi-Queue Block Layer) authored by Jens Axboe, Shaohua Li, and Christoph Hellwig.

### 1.1 The Collapse of the Legacy Single-Queue Architecture
In the legacy Linux block layer, every block device had a single `struct request_queue` protected by a single **global spinlock** (`queue_lock`).
- When mechanical hard drives (HDDs) delivered 100 to 200 IOPS, a single spinlock was negligible.
- With modern NVMe SSDs delivering **1,000,000+ IOPS** and servers scaling to 64–256 CPU cores, multi-core contention on `queue_lock` completely overwhelmed the kernel:
  - CPU cores spent **over 80% of their execution time spinning** on cache-line bounces of the global spinlock.
  - Throughput plateaued at ~100,000 IOPS regardless of the speed of the underlying flash memory.

```
Legacy Single-Queue Model (Severe Lock Contention):
CPU 0 ----\
CPU 1 ----->  [ Global Spinlock: queue_lock ]  ----> Single Request Queue ----> Device
CPU 2 ----/             (Cacheline Bouncing)
CPU N ---/
```

### 1.2 The Multi-Queue Revolution
`blk-mq` eliminated the global bottleneck by establishing a **two-tier queue hierarchy**:
1. **Software Staging Queues (`struct blk_mq_ctx`)**: Allocated per-CPU. Cores stage requests in lock-free local memory.
2. **Hardware Dispatch Queues (`struct blk_mq_hw_ctx`)**: Mapped directly to hardware submission queues exposed by modern NVMe or virtio-blk controllers.

```
blk-mq Two-Tier Hierarchy (Zero Lock Contention):
Per-CPU Software Staging Queues           Hardware Dispatch Queues       Physical Controller
+-------------------------------+         +-----------------------+      +-------------------+
| blk_mq_ctx (CPU 0)            | ------> | blk_mq_hw_ctx (HWQ 0) | ---> | NVMe SQ 0 / CQ 0  |
+-------------------------------+         +-----------------------+      +-------------------+
| blk_mq_ctx (CPU 1)            | ------/
+-------------------------------+
| blk_mq_ctx (CPU 2)            | ------> +-----------------------+      +-------------------+
+-------------------------------+         | blk_mq_hw_ctx (HWQ 1) | ---> | NVMe SQ 1 / CQ 1  |
| blk_mq_ctx (CPU 3)            | ------/ +-----------------------+      +-------------------+
+-------------------------------+
```

---

## 2. The Two-Tier Queue Architecture in Detail

### 2.1 Software Staging Queues (`struct blk_mq_ctx`)
Allocated per logical CPU using `alloc_percpu()`:
- When a thread submits a bio on CPU $K$, `blk-mq` routes the request to CPU $K$'s `blk_mq_ctx`.
- **Locking**: Protected by a per-CPU spinlock or lock-free ring buffer. Because only threads on the local CPU access this queue, cache lines remain resident in local L1/L2 caches without cross-socket cacheline invalidation (MESI protocol traffic is eliminated).

```c
struct blk_mq_ctx {
    struct {
        spinlock_t      lock;
        struct list_head rq_lists[HCTX_MAX_TYPES];
    } ____cacheline_aligned_in_smp;

    unsigned int        cpu;
    unsigned short      index_check;
    struct blk_mq_hw_ctx *hctxs[HCTX_MAX_TYPES];
};
```

### 2.2 Hardware Dispatch Queues (`struct blk_mq_hw_ctx`)
A `blk_mq_hw_ctx` represents an execution channel directly corresponding to an underlying device hardware queue.
- If an NVMe drive exposes 32 I/O Submission Queues, the block layer instantiates 32 hardware dispatch contexts.
- **CPU Mapping**: `blk-mq` maps the software queues of multiple CPU cores to a single hardware queue (e.g., 64 CPUs -> 16 HWQs = 4 CPUs per HWQ) using NUMA-aware affinity masks.

```c
struct blk_mq_hw_ctx {
    struct {
        spinlock_t              lock;
        struct list_head        dispatch;
        unsigned long           state;
    } ____cacheline_aligned_in_smp;

    struct delayed_work         run_work;
    struct request_queue       *queue;
    void                       *driver_data;
    struct sbitmap_queue        bitmap_tags;     /* Hardware Tag Allocator */
    struct blk_mq_ctx         **ctxs;
    unsigned int                nr_ctx;
    unsigned short              type;            /* Default, Read, Poll */
    unsigned short              queue_num;       /* Hardware queue index */
};
```

---

## 3. Scalable Tag Allocation: `sbitmap`

Every in-flight hardware request requires a unique command identifier (tag) so the host can correlate completions received from the controller.

### 3.1 Why Atomic Counters Fail at Scale
A simple atomic counter (`atomic_inc_return(&tag)`) causes severe cacheline bouncing across dozens of cores issuing millions of operations per second.

### 3.2 Scalable Bitmap (`sbitmap`)
Linux kernel's `sbitmap` partitions a large bitfield into multiple 64-bit words:
- Each CPU core is assigned a separate word or per-CPU cache.
- Finding a free tag uses fast hardware bitscan instructions (`__builtin_ctzll`).
- Cores allocate tags from their local words, eliminating cross-core synchronization until a word saturates.

```
sbitmap Array (Word-Level Partitioning):
Word 0 (CPU 0-3):   [01111111 11111111 ... ]  --> CPU 0 allocates bit 0 locally
Word 1 (CPU 4-7):   [11110111 11111111 ... ]  --> CPU 4 allocates bit 4 locally
Word 2 (CPU 8-11):  [11111111 01111111 ... ]  --> CPU 8 allocates bit 8 locally
```

---

## 4. Pluggable Schedulers in `blk-mq`

Under `blk-mq`, the role of the I/O scheduler shifted from ordering requests to minimize disk seek times to managing multi-queue concurrency and tail latencies:

### 4.1 `none` (Direct Pass-Through)
- **Best for**: Modern NVMe SSDs, Optane, RAM disks.
- Bypasses all software scheduling queues. Requests allocated from `sbitmap` are dispatched straight to the controller hardware queue via `queue_rq()`.
- Delivers the lowest CPU cycles per I/O (~100 nanoseconds of kernel overhead).

### 4.2 `mq-deadline` (Starvation Prevention)
- Maintains separate read and write FIFO queues sorted by expiration deadline (default: 500 ms for reads, 5000 ms for writes).
- Prioritizes read requests over writes to prevent read stalls in mixed workloads.

### 4.3 `kyber` (Target Latency Feedback)
- Developed by Facebook for high-density flash storage.
- Uses token buckets to track completion latency against configurable targets (e.g., read target 2 ms, write target 10 ms).
- If read latency spikes above target, Kyber throttles write queue depth, restoring read quality of service without complex configuration.

### 4.4 `bfq` (Budget Fair Queueing)
- Complex scheduler guaranteeing bandwidth proportions to different cgroups. Primarily used on slow SATA SSDs and mechanical disks where seeks dominate.

---

## 5. End-to-End Request Lifecycle in `blk-mq`

```
Userspace write() / io_uring
   |
   v
submit_bio(bio)
   |
   v
blk_mq_submit_bio(bio)
   |-- 1. Check bio_split() against hardware limits
   |-- 2. Attempt bio merging with active request on current CPU ctx
   |-- 3. If merge fails: blk_mq_alloc_request() via sbitmap tag
   |-- 4. Route to current CPU's blk_mq_ctx
   v
blk_mq_dispatch_rq_list(hctx)
   |-- 5. Batch dispatch requests to controller
   |-- 6. Call device driver: q->mq_ops->queue_rq(hctx, &bd)
   |      (e.g., nvme_queue_rq() writes 64B SQE and rings MMIO doorbell)
   v
Hardware Execution by Controller
   v
Interrupt Arrival / Completion Polling
   |-- 7. Device posts 16B CQE with Phase tag bit
   |-- 8. ISR or polling thread calls blk_mq_complete_request(rq)
   |-- 9. Invoke original bio_endio() callback
   +-- 10. Free tag back to sbitmap
```

---

## 6. Synthesis: BlockForge Concurrency Engine vs. `blk-mq`

| Dimension | Linux Kernel `blk-mq` | BlockForge Concurrency Engine (Phase 6 & 10) |
|---|---|---|
| **Staging Model** | Per-CPU `blk_mq_ctx` software queues | Per-producer lock-free SPSC / MPMC ring buffers |
| **Dispatch Model** | Hardware dispatch context (`blk_mq_hw_ctx`) | Async threadpool worker queues with work-stealing |
| **Tagging** | Scalable bitmap (`sbitmap`) | Slab allocator index / circular sequence numbers |
| **Scheduler Hooks** | Pluggable `mq-deadline`, `kyber`, `none` | Pluggable FIFO, Deadline, SCAN/Elevator (Phase 3) |
| **Hardware Mapping** | NUMA-aware multi-queue controller dispatch | io_uring multi-ring SQE/CQE dispatch |
