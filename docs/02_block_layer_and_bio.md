# Architectural Dissection: Linux Block Layer, `struct bio` & Request Merging

## 1. Executive Summary: The Block I/O Abstraction

The Linux Block Layer mediates between filesystems (or direct I/O engines) and storage device drivers (NVMe, SCSI, SATA, virtio-blk). Its primary responsibility is translating logical filesystem I/O operations into physical, hardware-aligned block requests while maximizing throughput through:
1. **Scatter-Gather Vectorization**: Transferring non-contiguous physical memory pages in a single hardware command.
2. **Request Merging & Sorting**: Combining adjacent sector requests to maximize sequentiality and minimize controller command overhead.
3. **Hardware Constraint Enforcement**: Splitting requests that exceed controller limits (maximum sectors, maximum scatter-gather segments, alignment boundaries).

---

## 2. Anatomy of `struct bio` and `struct bio_vec`

A `struct bio` is the atomic unit of I/O for the Linux block layer. It describes an active I/O operation against a block device, referencing one or more physical memory pages.

```
+-------------------------------------------------------------------------------+
|                                  struct bio                                   |
| bi_next: NULL        bi_disk: /dev/nvme0n1       bi_opf: REQ_OP_WRITE|REQ_SYNC|
| bi_iter.bi_sector: 0x4000 (LBA 16384)            bi_iter.bi_size: 16384 bytes |
| bi_vcnt: 4 segments                             bi_status: BLK_STS_OK        |
| bi_end_io: callback_fn                           bi_private: caller_ctx       |
+-------------------------------------------------------------------------------+
        |
        | bi_io_vec (Array of bio_vec structures)
        v
+-----------------------+-----------------------+-----------------------+
|   bio_vec [0]         |   bio_vec [1]         |   bio_vec [2]         |
| bv_page: Page Frame A | bv_page: Page Frame B | bv_page: Page Frame C |
| bv_len:  4096 bytes   | bv_len:  4096 bytes   | bv_len:  4096 bytes   |
| bv_offset: 0          | bv_offset: 0          | bv_offset: 0          |
+-----------------------+-----------------------+-----------------------+
```

### 2.1 `struct bio_vec` (Scatter-Gather Element)
Each `bio_vec` represents a contiguous segment of physical memory within a single page frame:

```c
struct bio_vec {
    struct page     *bv_page;    /* Pointer to physical page frame */
    unsigned int     bv_len;     /* Length of segment in bytes */
    unsigned int     bv_offset;  /* Byte offset within bv_page */
};
```

### 2.2 `struct bvec_iter` (Vector Iterator)
The block layer advances through a bio's payload without mutating the underlying vector table. This is critical for bio splitting and partial completions:

```c
struct bvec_iter {
    sector_t         bi_sector;  /* Current logical block address (512-byte units) */
    unsigned int     bi_size;    /* Residual I/O size remaining in bytes */
    unsigned int     bi_idx;     /* Current index into bi_io_vec array */
    unsigned int     bi_bvec_done;/* Bytes already completed within current bio_vec */
};
```

### 2.3 `struct bio` Definition
```c
struct bio {
    struct bio          *bi_next;        /* Request queue linking pointer */
    struct block_device *bi_bdev;        /* Target block device */
    blk_opf_t            bi_opf;         /* Operation & flags: REQ_OP_*, REQ_SYNC */
    unsigned short       bi_flags;       /* BIO_UPTODATE, BIO_CLONED, etc. */
    unsigned short       bi_ioprio;      /* I/O priority level */
    blk_status_t         bi_status;      /* Completion status code */
    struct bvec_iter     bi_iter;        /* Vector progression iterator */
    bio_end_io_t        *bi_end_io;      /* Completion callback */
    void                *bi_private;     /* Caller context pointer */
    unsigned short       bi_vcnt;        /* Number of bio_vec elements */
    unsigned short       bi_max_vecs;    /* Maximum allocated bio_vec capacity */
    atomic_t             __bi_cnt;       /* Reference count */
    struct bio_vec      *bi_io_vec;      /* Pointer to bio_vec array */
    struct bio_set      *bi_pool;        /* Owning memory pool */
};
```

---

## 3. Memory Allocation Safety: `bioset` & `mempool_t`

### 3.1 The Memory Inversion Deadlock Problem
Consider a system with low available RAM where the kernel flusher thread attempts to write out dirty page cache pages to disk:
1. Writing dirty pages requires allocating a new `struct bio`.
2. If `kmalloc()` is called and RAM is exhausted, `kmalloc()` triggers memory reclamation.
3. Memory reclamation attempts to flush more dirty pages, which requires allocating more bios!
4. Result: **System deadlock (Out-of-Memory Liveloop)**.

### 3.2 The Linux `bioset` Solution
To guarantee forward progress, the Linux block layer allocates bios from dedicated preallocated memory pools (`struct bio_set` backed by `mempool_t`).
- Each `bio_set` contains pre-allocated bio descriptors and bio_vec arrays.
- If dynamic allocation fails, `bio_alloc_bioset()` falls back to the reserved pool, ensuring dirty pages can always be dispatched to disk and freed.

---

## 4. Hardware Constraints & Bio Splitting (`bio_split()`)

Physical storage controllers have hardware limits defined in `/sys/block/<dev>/queue/`:
- `max_sectors_kb`: Maximum total bytes in a single transfer (e.g., 1280 KB).
- `max_segments`: Maximum scatter-gather DMA entries (e.g., 128 or 256).
- `seg_boundary_mask`: Hardware DMA address alignment boundary (e.g., 0xFFFFFFFF for 4GB boundaries).

If a filesystem submits a 2 MB bio to a controller supporting only 1 MB per transfer, the block layer invokes `bio_split()`:

```c
struct bio *bio_split(struct bio *bio, int sectors, gfp_t gfp, struct bio_set *bs);
```

```
Original Bio (2048 KB):
[========================================================================]
                                    | bio_split()
                                    v
Bio Split 1 (1024 KB):                 Bio Split 2 (1024 KB):
[================================]     [================================]
bi_iter.bi_size: 1048576               bi_iter.bi_size: 1048576
bi_end_io: bio_chain_endio             bi_end_io: original_end_io
```

- **`bio_chain()`**: Links the split child bio to the parent. The completion callback decrements an atomic counter on the parent; only when all child splits complete is the caller's original `bi_end_io` invoked.

---

## 5. Request Merging: Front-Merge, Back-Merge & Schedulers

When multiple bios arrive at the block layer, the I/O elevator checks whether they target contiguous physical sectors on disk:

```
Existing Request in Dispatch Queue:
LBA Range: [1000 - 1007] (8 sectors)

Scenario A: Back Merge (Most Common in Sequential Writes)
New Bio arriving: LBA Range [1008 - 1015] (8 sectors)
Action: Bio appended to the tail of the request.
Merged Request: [1000 - 1015] (16 sectors, 1 command)

Scenario B: Front Merge
New Bio arriving: LBA Range [992 - 999] (8 sectors)
Action: Bio prepended to the head of the request.
Merged Request: [992 - 1015] (24 sectors, 1 command)
```

Merging reduces controller queue overhead, interrupts, and PCI bus transactions by a factor of 4x to 32x for sequential workloads.

---

## 6. Synthesis: BlockForge Request Engine vs. Linux Block Layer

| Feature | Linux Block Layer (`struct bio` / `request`) | BlockForge Engine (`bf_request_t`, Phase 2) |
|---|---|---|
| **Payload Representation** | Scatter-gather `bio_vec` physical page arrays | Single aligned contiguous buffer pointer (`void *buffer`) |
| **Offset Tracking** | `bvec_iter` (sector-based 512B index) | 64-bit Logical Block Address (`lba`) |
| **Splitting Support** | Dynamic `bio_split()` with chaining | Boundary validation returning `BF_ERR_OUT_OF_BOUNDS` |
| **Elevator Schedulers** | Pluggable `none`, `mq-deadline`, `bfq`, `kyber` | Pluggable FIFO, Deadline, SCAN/Elevator (Phase 3) |
| **Allocation Pool** | `mempool_t` / `bio_set` | Preallocated Bonwick Slab allocator (Phase 5) |
| **Completion Path** | Asynchronous bottom-half callback `bi_end_io` | ThreadPool notification / async completion queue (Phase 10) |
