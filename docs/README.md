# BlockForge documentation

BlockForge is a storage engine written in C17. It is a library of storage building blocks (an I/O request engine, schedulers, a 4 KiB page cache, a write-ahead log with crash recovery, CRC32C integrity, software RAID, copy-on-write snapshots, NVMe-over-TCP) plus a Linux kernel module that registers a real `blk-mq` block device, `/dev/blockforge0`.

Everything in this folder describes the code as it is today, with measurements from a real Linux machine. Where the project is not yet finished, this documentation says so.

![BlockForge architecture](images/diagrams/architecture.svg)

## At a glance

| What | Result | Where it was measured |
|---|---|---|
| Unit and integration tests | **140 tests in 24 suites, all passing** in 8 build configurations (gcc and clang × debug, ASan, TSan, release), `-Werror` | Ubuntu 24.04, kernel 7.0, EC2 m7i-flex.large |
| Kernel block device `/dev/blockforge0` | **702K random-read IOPS, 761K random-write IOPS** (fio, 4 KiB, io_uring, QD 32 × 4 jobs) | Same host. The device is RAM-backed, so this measures the driver and `blk-mq`, not a disk |
| Async I/O against a real disk | **io_uring 2.8K IOPS at QD 1** vs 1.6K for synchronous `pread`, then flat at the volume's ~3K limit | `O_DIRECT` on an EBS gp3 volume (3,000 IOPS baseline) |
| WAL group commit | **4,191 durable commits/s** batching 16 per `fdatasync`, vs 452/s with one `fdatasync` each (9.3×) | Same EBS volume |
| Userspace page cache | **2.0× IOPS** on a hotspot read workload (LRU, 68% hit ratio) vs uncached `O_DIRECT` reads | Same EBS volume |
| Lock-free MPMC ring | **31M msgs/s** with 4 producers and 4 consumers, 3.9× a mutex queue | In memory |

## Read next

| Document | What it covers |
|---|---|
| [Architecture](ARCHITECTURE.md) | How the pieces fit: layer map, the block-device stack, the request lifecycle, the WAL and recovery, integrity and self-healing, RAID, snapshots, NVMe-oF and the kernel module. Diagrams throughout. |
| [Getting started](GETTING_STARTED.md) | Build, test, run the benchmarks and CLI tools, and load the kernel module. |
| [Test and benchmark results](RESULTS.md) | Every screenshot from the Linux test run, what each number means, and which numbers come from a real disk versus memory. |

The numbered whitepapers (`00_…` to `18_…`) go deeper into individual subjects, such as Linux `blk-mq` internals, the NVMe driver, `io_uring`, ARIES recovery and erasure coding. Start with [`00_master_architecture_and_design.md`](00_master_architecture_and_design.md).

## Project status and known limitations

These are stated plainly so nobody is surprised:

1. **There is no single top-level API yet.** The main README shows a `bf_open` / `bf_submit` / `bf_poll` API. Those functions do not exist. Today each subsystem has its own API (`bf_engine_*`, `bf_page_cache_*`, `bf_wal_*`, `bf_raid_*`, `bf_thin_volume_*` and so on).
2. **The components are not wired into one I/O path.** They share the `bf_block_device_t` interface, so they can be stacked (see [the device stack](ARCHITECTURE.md#2-the-block-device-stack)), and the tests exercise them that way. But no single code path takes a request through the scheduler, then the cache, then the WAL, then the disk.
3. **Disk benchmarks are capped by the test volume.** The Linux numbers come from an EBS gp3 volume with a 3,000 IOPS baseline. The ceiling you see in the async I/O results is the volume, not BlockForge.
4. **The kernel module's ~700K IOPS is against RAM.** `/dev/blockforge0` stores its data in `vzalloc` memory. The fio result shows the driver's `blk-mq` path is efficient. It does not show disk performance.
5. **Some benchmarks run on buffered files.** The scheduler, crash, WAL-append and integrity benchmarks open their image files without `O_DIRECT`, so their very high IOPS (up to 1.5M) mostly measure memory and the Linux page cache. [Results](RESULTS.md) marks each one.
6. **Housekeeping gaps.** `examples/` and `configs/` are empty, and the CI workflow in `.github/workflows/` is likely to fail as written: its format check runs `clang-format` with no `.clang-format` file in the repo, and its sanitizer jobs only run `test_core` rather than all 24 suites.
