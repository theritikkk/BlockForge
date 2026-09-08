# Architectural Dissection: Linux VFS, Page Cache & Writeback Subsystems

## 1. Executive Summary & Storage Stack Hierarchy

The Linux Virtual Filesystem (VFS) and Page Cache form the fundamental abstraction layer mediating between userspace system calls (`read`, `write`, `pread64`, `pwrite64`, `sync`, `fsync`) and physical block storage devices. In modern high-throughput, low-latency storage engines, understanding this layer is paramount to:
1. Maximizing cache hit ratios while minimizing memory allocation latency.
2. Preventing uncoordinated dirty page writeback storms that cause tail-latency spikes ($p99$ / $p99.9$).
3. Selecting the optimal I/O path: buffered page-cache I/O vs. direct I/O (`O_DIRECT`) vs. asynchronous kernel submission (`io_uring`).

```
+-------------------------------------------------------------------------+
|                        Userspace Application                            |
|             (e.g., BlockForge Engine / DBMS / Key-Value Store)          |
+-------------------------------------------------------------------------+
                                    |
          +-------------------------+-------------------------+
          | Buffered I/O                                      | Direct I/O (O_DIRECT)
          v                                                   v
+-----------------------------+                     +---------------------+
|        VFS Layer            |                     |   VFS Direct Path   |
| (struct file, inode, dentry)|                     | (iomap / dio engine)|
+-----------------------------+                     +---------------------+
          |                                                   |
          v                                                   |
+-----------------------------+                               |
|         Page Cache          |                               |
|  (struct folio / page,      |                               |
|   XArray radix tree)        |                               |
+-----------------------------+                               |
          |                                                   |
          | Background Flusher (wb_workfn)                    |
          v                                                   v
+-------------------------------------------------------------------------+
|                        Block I/O Layer (struct bio)                     |
+-------------------------------------------------------------------------+
```

---

## 2. VFS Core Data Structures & Dispatch Tables

The VFS defines an object-oriented interface implemented via C structure pointer tables:

### 2.1 `struct file` (Open File Description)
Represents an active, open file instance created by `sys_openat()`. Multiple file descriptors in the same process or across processes (`fork()`) can point to a single `struct file`.

```c
struct file {
    union {
        struct llist_node    fu_llist;
        struct rcu_head      fu_rcuhead;
    } f_u;
    struct path              f_path;         /* Contains dentry and vfsmount */
    struct inode            *f_inode;        /* Cached pointer to inode */
    const struct file_operations *f_op;      /* Operation dispatch table */
    spinlock_t               f_lock;
    atomic_long_t            f_count;        /* Reference counter */
    unsigned int             f_flags;        /* O_RDONLY, O_DIRECT, O_SYNC, etc. */
    fmode_t                  f_mode;         /* FMODE_READ, FMODE_WRITE, FMODE_LSEEK */
    struct mutex             f_pos_lock;     /* Serializes ppos updates */
    loff_t                   f_pos;          /* Current file offset */
    struct address_space    *f_mapping;      /* Pointer to page cache address_space */
} __attribute__((aligned(4)));
```

### 2.2 `struct inode` (Filesystem Metadata Object)
Represents the actual file entity on storage (size, permissions, timestamps, block pointers).

```c
struct inode {
    umode_t                  i_mode;         /* File type & permissions */
    unsigned short           i_opflags;
    kuid_t                   i_uid;
    kgid_t                   i_gid;
    unsigned int             i_flags;
    const struct inode_operations *i_op;     /* Inode dispatch: create, lookup, mkdir */
    struct super_block      *i_sb;           /* Superblock pointer */
    struct address_space    *i_mapping;      /* Page cache mapping */
    unsigned long            i_ino;          /* Inode number */
    loff_t                   i_size;         /* File size in bytes */
    struct timespec64        i_atime;
    struct timespec64        i_mtime;
    struct timespec64        i_ctime;
    spinlock_t               i_lock;
    unsigned short           i_bytes;
    u8                       i_blkbits;      /* Sector shift: 9=512, 12=4096 */
    blkcnt_t                 i_blocks;       /* Number of 512B sectors allocated */
    const struct file_operations *i_fop;     /* Default file operations */
    struct address_space     i_data;         /* Embedded address_space for page cache */
};
```

### 2.3 `struct address_space` (Page Cache Container)
The central bridge between an inode and physical RAM pages. It manages cached pages using an **XArray** (formerly radix tree).

```c
struct address_space {
    struct inode            *host;           /* Owning inode */
    struct xarray            i_pages;        /* XArray tree storing cached folios/pages */
    gfp_t                    gfp_mask;       /* Memory allocation flags for page alloc */
    atomic_t                 i_mmap_writable;
    struct rb_root_cached    i_mmap;         /* Tree of memory-mapped memory areas (vma) */
    unsigned long            nrpages;        /* Total number of pages cached */
    pgoff_t                  writeback_index;/* Next page offset to scan for writeback */
    const struct address_space_operations *a_ops; /* Page cache dispatch hooks */
    unsigned long            flags;          /* AS_EIO, AS_ENOSPC, AS_MM_ALL_LOCKS */
    errseq_t                 wb_err;         /* Writeback error sequence tracking */
};
```

---

## 3. Page Cache Architecture: From `struct page` to `struct folio`

### 3.1 The Legacy `struct page` Problem
Historically, Linux represented every 4096-byte physical page frame with a 64-byte `struct page`. For compound pages (e.g., 2 MB HugeTLB or Transparent Huge Pages), the kernel chained a "head page" with multiple "tail pages".
- Functions accepting `struct page*` had to constantly call `compound_head(page)` to resolve flags and references.
- This introduced severe branch mispredictions and atomic reference counter thrashing across multi-page I/O operations.

### 3.2 Modern Linux 6.x `struct folio`
Introduced by Matthew Wilcox, a `struct folio` is guaranteed by the type system to always be a **head page** (either a single 4KB page or the head of a multi-page allocation).
- Guarantees `folio_order(folio)` returns 0 for 4KB or $N$ for $2^N$ contiguous pages.
- Reduces atomic operations: manipulating 64 KB of data in a single order-4 folio requires only **1 atomic reference change** instead of 16 individual page reference changes.

```
Individual 4KB Pages (Legacy):
[page 0]  [page 1]  [page 2] ... [page 15]  --> 16 separate XArray lookups & refcounts

Single Multi-Order Folio (Order 4 = 64KB):
+-------------------------------------------------------------------------+
| Folio Head (64-byte descriptor): order=4, flags, mapping, index=0       |
| Direct 64KB contiguous physical allocation                              |
+-------------------------------------------------------------------------+
```

### 3.3 Page Cache Page States & XArray Tagging
The XArray indexes pages by file offset (`pgoff_t = byte_offset >> PAGE_SHIFT`).
In addition to storing pointers, the XArray maintains **3 hardware-accelerated tags**:
1. `PAGECACHE_TAG_DIRTY`: At least one page in this subtree has been modified and requires writeback to storage.
2. `PAGECACHE_TAG_WRITEBACK`: Page is currently under active I/O transfer to the block layer.
3. `PAGECACHE_TAG_TOWRITE`: Snapshot tag taken at the start of a `sync()` cycle to avoid infinite loops when callers continuously write new dirty pages.

---

## 4. Kernel Writeback Subsystem: Mechanisms & Tunables

When an application performs a buffered write (`write()`), data is copied from user memory to kernel page cache via `copy_from_user()`. The page is marked `PG_dirty` and the corresponding XArray node is tagged with `PAGECACHE_TAG_DIRTY`. The write returns immediately with minimal latency.

### 4.1 Writeback Triggers
The kernel flushes dirty pages back to physical media under three distinct triggers:
1. **Periodic Flush**: Controlled by timer (`dirty_writeback_centisecs`). Flushes pages older than `dirty_expire_centisecs`.
2. **Memory Pressure / Background Threshold**: When total dirty pages exceed `dirty_background_ratio` (or `dirty_background_bytes`), kernel worker threads (`kworker/u:X` running `wb_workfn`) start asynchronous flushing.
3. **Synchronous Throttling**: When dirty pages exceed `dirty_ratio` (or `dirty_bytes`), the calling process is **blocked** inside `balance_dirty_pages_ratelimited()`, forced to write dirty pages itself before accepting new writes.

### 4.2 Linux VM Tunables (`/proc/sys/vm/`)

| Tunable | Default | High-Performance Storage Recommendation | Systems Rationale |
|---|---|---|---|
| `vm.dirty_background_ratio` | 10% | **3% - 5%** | Starts flushing earlier in smaller chunks, avoiding massive write spikes. |
| `vm.dirty_ratio` | 20% | **8% - 10%** | Keeps the ceiling low so applications never stall for seconds during buffer saturation. |
| `vm.dirty_background_bytes` | 0 (disabled) | **128 MiB - 256 MiB** | On 512 GB RAM systems, 10% is 51 GB! Byte limits prevent buffering gigabytes of unwritten data. |
| `vm.dirty_bytes` | 0 (disabled) | **512 MiB - 1 GiB** | Clamps max unwritten data to controller write-buffer absorption rate. |
| `vm.dirty_expire_centisecs` | 3000 (30 s) | **1000 - 1500 (10-15 s)** | Reduces data loss window on power failure. |
| `vm.dirty_writeback_centisecs`| 500 (5 s) | **100 - 250 (1-2.5 s)** | Wakes up background flush threads more frequently for smoother I/O streams. |

---

## 5. Direct I/O (`O_DIRECT`): Bypassing the Page Cache

### 5.1 When to Use `O_DIRECT`
While the page cache is beneficial for workloads exhibiting strong temporal or spatial locality, it introduces severe bottlenecks for high-throughput block engines:
1. **Double Buffering**: Data resides in both application memory and kernel page cache, cutting usable RAM in half.
2. **CPU Copy Overhead**: `copy_from_user()` / `copy_to_user()` burns CPU memory bandwidth (memory bus becomes the bottleneck at >10 GB/s).
3. **Writeback Jitter**: Unpredictable flusher thread wakeups cause latency spikes.

### 5.2 Direct I/O Execution Path
When an open file descriptor includes `O_DIRECT`:
```
sys_write()
  -> vfs_write()
    -> new_sync_write()
      -> file->f_op->write_iter()
        -> ext4_file_write_iter() / generic_file_direct_write()
          -> iomap_dio_rw()
            -> pin_user_pages_fast()       <-- Pins userspace physical RAM pages
            -> blkdev_direct_IO()
              -> bio_alloc_bioset()        <-- Allocates struct bio
              -> bio_add_page()            <-- References pinned userspace pages
              -> submit_bio()              <-- Dispatches directly to block queue!
```

### 5.3 Direct I/O Constraints
- **Address Alignment**: Buffer pointer in userspace must be aligned to the block device's logical sector size (typically 512 or 4096 bytes; `posix_memalign`).
- **Length Alignment**: I/O length must be a multiple of logical sector size.
- **File Offset Alignment**: Target file offset must be sector-aligned.

---

## 6. Synthesis: BlockForge Page Cache vs. Linux Kernel Page Cache

| Dimension | Linux Kernel Page Cache | BlockForge Userspace Page Cache (Phase 4) |
|---|---|---|
| **Memory Space** | Kernel space physical page frames | Contiguous preallocated userspace memory arena |
| **Lookup Index** | Concurrent XArray (radix tree with RCU) | Cache-aligned open-addressing / chaining hash table |
| **Eviction Policy** | Two-list Active/Inactive LRU (`lruvec`) | Pluggable LRU (doubly linked list) and Clock (second-chance) |
| **Writeback Mechanics** | Asynchronous kernel flusher workqueues (`wb_workfn`) | Background writeback thread with dirty ratio threshold |
| **Direct I/O Support** | Direct page pinning bypassing `address_space` | Direct device bypass via `bf_block_device_t` |
| **Context Switch Overhead** | Incurred on every syscall boundary | Zero syscall overhead; executed entirely in userspace |
