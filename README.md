# BlockForge

**A High-Performance Linux Storage and Block I/O Engine**

BlockForge is a production-grade Linux systems project designed to explore and implement modern storage architecture, block layer mechanisms, concurrency primitives, crash consistency, and kernel/userspace interfaces in C17.

> **Documentation:** start at [`docs/README.md`](docs/README.md) for the architecture with diagrams, a getting-started guide, measured test and benchmark results with screenshots, and the project's current status and known limitations.

---

## High-Level Architecture

```
                          +---------------------------------------+
                          |           APPLICATION LAYER           |
                          +---------------------------------------+
                                              |
                                              | Submit read / write / flush
                                              v
                          +---------------------------------------+
                          |           BLOCKFORGE API              |
                          |  - bf_open / bf_close / bf_submit     |
                          |  - bf_poll / bf_wait / bf_sync        |
                          +---------------------------------------+
                                              |
                                              v
                          +---------------------------------------+
                          |        REQUEST LAYER (Phase 2)        |
                          |  - struct bf_request                  |
                          |  - Submission / Completion tracking   |
                          |  - Zero-copy buffer management        |
                          +---------------------------------------+
                                              |
                                              v
                          +---------------------------------------+
                          |       I/O SCHEDULER (Phase 3)         |
                          |  - Pluggable: FIFO, Deadline, SCAN    |
                          |  - Request merging & reordering       |
                          |  - Backpressure & Queue Depth control |
                          +---------------------------------------+
                                              |
                                              v
                          +---------------------------------------+
                          |       PAGE / BLOCK CACHE (Phase 4)    |
                          |  - 4 KB Page cache (LRU / Clock)      |
                          |  - Clean / Dirty writeback tracking   |
                          |  - Hash table lookup (O(1))           |
                          +---------------------------------------+
                                              |
                                              v
                          +---------------------------------------+
                          |      WAL / JOURNAL ENGINE (Phase 7)   |
                          |  - Append-only log + CRC32C checksums |
                          |  - Atomic checkpoints & replay        |
                          |  - Crash consistency guarantees       |
                          +---------------------------------------+
                                              |
                                              v
                          +---------------------------------------+
                          |       STORAGE BACKEND INTERFACE       |
                          |      (struct bf_storage_backend)      |
                          +-------------------+-------------------+
                                              |
                     +------------------------+------------------------+
                     |                                                 |
                     v                                                 v
    +---------------------------------+               +---------------------------------+
    |   POSIX Backend (Phase 1/10)    |               |    io_uring Backend (Phase 10)  |
    |  - pread() / pwrite() / fsync() |               |  - SQE submission / CQE reaping |
    |  - O_DIRECT, O_SYNC             |               |  - Fixed buffers, Kernel polling|
    +---------------------------------+               +---------------------------------+
                     |                                                 |
                     +------------------------+------------------------+
                                              |
                                              v
==================================== LINUX KERNEL BOUNDARY ====================================
                                              |
                                              v
                               +-----------------------------+
                               |     Linux VFS / Syscalls    |
                               +-----------------------------+
                                              |
                                              v
                               +-----------------------------+
                               |     Linux Page Cache        |
                               |    (Bypassed by O_DIRECT)   |
                               +-----------------------------+
                                              |
                                              v
                               +-----------------------------+
                               |      Block Layer (blk-mq)   |
                               |   Hardware Dispatch Queues  |
                               +-----------------------------+
                                              |
                                              v
                               +-----------------------------+
                               |     NVMe Driver / Controller|
                               +-----------------------------+
                                              |
                                              v
                               +-----------------------------+
                               |       NVMe Flash / SSD      |
                               +-----------------------------+
```

---

## Repository Layout

```
BlockForge/
├── .github/workflows/ci.yml       # Continuous integration across GCC, Clang, and Sanitizers
├── configs/                       # Runtime configuration files
├── docs/                          # In-depth architectural whitepapers
├── include/blockforge/            # Public and subsystem C headers
│   ├── core.h                     # Core types, error codes, alignment macros, attributes
│   └── version.h                  # Version metadata
├── src/                           # Internal implementation modules
│   └── core/                      # Engine runtime lifecycle, error strings
├── tests/                         # Unit, integration, concurrency, and crash suites
│   ├── test_framework.h           # Lightweight, zero-dependency C test framework
│   └── unit/                      # Modular unit test binaries
├── benchmarks/                    # Latency, IOPS, and throughput benchmark harnesses
├── scripts/                       # Performance profiling and fault-injection scripts
├── tools/                         # CLI utilities and inspection tools
├── kernel/                        # Out-of-tree Linux kernel module (Phases 14-15)
├── examples/                      # Consumer example applications
├── Makefile                       # GNU Makefile with strict compiler warnings & sanitizers
├── LICENSE                        # MIT License
└── README.md                      # Project documentation
```

---

## Build System & Prerequisites

### Prerequisites
- **Target OS**: Ubuntu 24.04 LTS (x86_64) or compatible Linux distribution
- **Compiler**: GCC 11+ or Clang 14+
- **Language Standard**: ISO C17 (`-std=c17`)
- **Build Tool**: GNU Make

### Build Targets

```bash
# Build in debug mode with symbols and zero optimizations (-O0 -g3)
make debug

# Run all test suites
make test

# Build and run with AddressSanitizer and UndefinedBehaviorSanitizer
make asan
./bin/test_core

# Build and run with ThreadSanitizer
make tsan
./bin/test_core

# Build in optimized release mode (-O2)
make release

# Run static analysis
make check

# Auto-format all code
make format

# Clean all build artifacts
make clean
```

---

## Strict Compiler Diagnostics

All builds compile with `-Werror` and strict flags:
- `-Wall -Wextra -Wpedantic`
- `-Wconversion` and `-Wsign-conversion` (preventing silent offset truncation bugs)
- `-Wshadow` (preventing variable shadowing)
- `-Wstrict-prototypes` and `-Wmissing-prototypes` (strict C function signatures)
- `-Wpointer-arith` and `-Wwrite-strings`

---

## Development Roadmap

- [x] **Phase 0 — Engineering Foundation**: Strict Makefile, C17 POSIX standard, sanitizers, zero-dependency test framework, initial commit.
- [x] **Phase 1 — Block Device Simulator**: Virtual block device backed by file, `O_DIRECT`, 4096-byte alignment, boundary checks, error codes.
- [x] **Phase 2 — Request Engine**: `struct bf_request`, lifecycle states, submission/completion queues, backpressure.
- [x] **Phase 3 — I/O Scheduler**: Pluggable scheduling: FIFO, Deadline (starvation prevention), SCAN/Elevator (LBA sorting).
- [x] **Phase 4 — Page Cache**: 4 KB userspace cache, hash lookup table, LRU and Clock eviction algorithms, dirty writeback.
- [x] **Phase 5 — Memory Management**: Buffer pools, aligned allocation (`posix_memalign`), cache-line padding.
- [x] **Phase 6 — Concurrency**: Multithreaded pipeline, C11 atomics, memory barriers (acquire/release), lock-free ring buffers.
- [x] **Phase 7 — Write-Ahead Log (WAL)**: Append-only journal, log records, LSN, checkpoints, replay.
- [x] **Phase 8 — Crash Consistency**: Fault-injection framework, consistency checker, crash recovery.
- [x] **Phase 9 — Checksums & Integrity**: CRC32C implementation, bit-rot detection, torn-write verification.
- [x] **Phase 10 — Asynchronous I/O**: `io_uring` backend vs. synchronous `pread`/`pwrite`.
- [x] **Phase 11 — Observability**: Latency percentiles (p50/p95/p99), IOPS, Prometheus exporter.
- [x] **Phase 12 — Performance Lab**: Benchmark scripts, `perf stat` hardware counter analysis, performance profiler, regression detector.
- [x] **Phase 13 — Linux Internals Study**: Dissection of VFS, page cache, `struct bio`, `blk-mq`, NVMe, layout introspection, and end-to-end simulation.
- [x] **Phase 14 — Linux Kernel Module**: Out-of-tree char device/sysfs module, safe user/kernel communication.
- [x] **Phase 15 — Virtual Block Device**: Real `/dev/blockforge0` kernel block driver using `blk-mq`.
- [x] **Phase 16 — NVMe Research Track**: Linux NVMe driver source audit, MMIO doorbells, DMA mappings.
- [x] **Phase 17 — NVMe Emulation**: QEMU virtual NVMe setup and experimentation.
- [x] **Phase 18 — Production Engineering**: Signals, structured logging, CLI argument parsing, graceful shutdown.
- [x] **Phase 19 — Hardened Testing**: Stress suites, fuzzing, concurrency race tests under ASan/TSan.
- [x] **Phase 20 — Documentation**: Comprehensive whitepapers documenting implementation and measurements.
- [x] **Phase 21 — Final Resume Project**: Defensible, measurement-backed resume bullets and interview defense guide.
- [x] **Phase 22 — NVMe-over-Fabrics (NVMe-oF / TCP)**: Wire-level PDU framing (NVMe 2.0 TP 8000), storage target daemon exporting multi-namespace virtual NVMe drives (Conventional & ZNS), client initiator library, zero-RTT in-capsule writes, and in-memory mock transport for deterministic testing.
- [x] **Phase 23 — Software-Defined RAID (0, 1, 5, 6) & Galois Field Erasure Coding**: Software-defined multi-topology RAID virtual block devices implementing `bf_block_device_ops_t`, finite field $GF(2^8)$ arithmetic engine ($0x11D$ polynomial, $O(1)$ log/exp tables, vector MAC, $2 \times 2$ matrix solver), Left-Symmetric $P+Q$ rotation, on-the-fly degraded XOR/Galois reconstruction, online background rebuilding, and self-healing parity scrubbing.
- [x] **Phase 24 — Copy-on-Write (CoW) Snapshots, Thin Provisioning & Zero-Copy Clones**: Reference-counted physical storage pool (`bf_storage_pool_t`) supporting 3,200:1 overcommit, two-level hierarchical sparse block map (`bf_block_map_t`) with zero-block inline deduplication, point-in-time read-only CoW snapshots (`bf_snapshot_t`), writable zero-copy clones (`bf_clone_t`), instantaneous snapshot rollback (`bf_snapshot_rollback`), and Change Block Tracking (CBT) delta diff generation.

> **Status**: All 24 phases are **100% complete, verified, and committed**!  
> For career portfolios and hiring managers, review the [Executive Portfolio & Project Showcase](RESUME_PROJECT_SHOWCASE.md) and the [Defensible Resume Bullets & Systems Interview Defense Guide](docs/15_defensible_resume_bullets_and_interview_guide.md).

---

## Architectural Whitepapers & Systems Documentation

BlockForge includes an extensive suite of 19 technical whitepapers and systems engineering guides located in [`docs/`](docs/):

1. [`00_master_architecture_and_design.md`](docs/00_master_architecture_and_design.md) — End-to-end system architecture, component topology, lock hierarchy, and storage layout.
2. [`01_vfs_and_pagecache.md`](docs/01_vfs_and_pagecache.md) — Linux VFS, inode/dentry caches, address spaces, and kernel page cache.
3. [`02_block_layer_and_bio.md`](docs/02_block_layer_and_bio.md) — Linux block layer, `struct bio`, bio vectors, and block request queues.
4. [`03_blk_mq_architecture.md`](docs/03_blk_mq_architecture.md) — Linux Multi-Queue Block Layer (`blk-mq`), software staging queues, and hardware dispatch queues.
5. [`04_nvme_driver_internals.md`](docs/04_nvme_driver_internals.md) — Linux NVMe driver architecture, PCIe initialization, MSI-X interrupt routing, and SQ/CQ queues.
6. [`05_kernel_module_architecture.md`](docs/05_kernel_module_architecture.md) — BlockForge Linux Kernel Module (`/dev/blockforge_ctl`), IOCTL protocol, and sysfs tree.
7. [`06_virtual_block_device_and_blk_mq.md`](docs/06_virtual_block_device_and_blk_mq.md) — Virtual block device driver (`/dev/blockforge0`), `blk-mq` queue tags, and discard/flush barriers.
8. [`07_nvme_driver_source_audit_and_dma.md`](docs/07_nvme_driver_source_audit_and_dma.md) — Linux NVMe driver source audit, MMIO doorbells, PRP/SGL DMA mappings, and phase-tag completions.
9. [`08_qemu_nvme_emulation_guide.md`](docs/08_qemu_nvme_emulation_guide.md) — QEMU NVMe multi-namespace emulation, Zoned Namespaces (ZNS - NVMe TP 4048), and SMART logs.
10. [`09_production_engineering_and_operations.md`](docs/09_production_engineering_and_operations.md) — POSIX async-signal safety, self-pipe trick, prioritized graceful shutdown, and structured logging.
11. [`10_hardened_testing_fuzzing_and_concurrency.md`](docs/10_hardened_testing_fuzzing_and_concurrency.md) — Mutation fuzzing, TSan data race detection, and multi-threaded stress testing.
12. [`11_storage_engine_and_cache_architecture.md`](docs/11_storage_engine_and_cache_architecture.md) — Userspace 4 KB page cache, Fibonacci multiplicative hashing, LRU vs. Clock eviction, and I/O schedulers.
13. [`12_crash_consistency_wal_and_aries_recovery.md`](docs/12_crash_consistency_wal_and_aries_recovery.md) — Write-Ahead Logging, 3-phase ARIES crash recovery, torn write handling, and sub-100μs self-healing.
14. [`13_asynchronous_io_and_io_uring_deep_dive.md`](docs/13_asynchronous_io_and_io_uring_deep_dive.md) — Linux `io_uring` direct kernel ABI, lock-free ring coordination, memory barriers, and queue depth scaling.
15. [`14_empirical_measurements_and_performance_compendium.md`](docs/14_empirical_measurements_and_performance_compendium.md) — Consolidated benchmark compendium synthesizing performance across all subsystems.
16. [`15_defensible_resume_bullets_and_interview_guide.md`](docs/15_defensible_resume_bullets_and_interview_guide.md) — Defensible resume bullets, 7 architectural defense scenarios, and systems interview Q&A.
17. [`16_nvme_over_fabrics_tcp_architecture.md`](docs/16_nvme_over_fabrics_tcp_architecture.md) — NVMe-over-Fabrics (NVMe-oF / TCP) TP 8000 specification, PDU framing, zero-roundtrip in-capsule writes, and ZNS over TCP fabric.
18. [`17_software_defined_raid_and_erasure_coding.md`](docs/17_software_defined_raid_and_erasure_coding.md) — Software-Defined RAID (0, 1, 5, 6) & $GF(2^8)$ Erasure Coding, Left-Symmetric $P+Q$ rotation, RMW mechanics, and dual-failure reconstruction.
19. [`18_copy_on_write_snapshots_and_thin_provisioning.md`](docs/18_copy_on_write_snapshots_and_thin_provisioning.md) — Copy-on-Write (CoW) Snapshots, Thin Provisioning & Zero-Copy Clones, two-level sparse block map, reference counting state machine, overcommit physics, and Change Block Tracking (CBT).

---

## License

This project is licensed under the MIT License - see the [LICENSE](LICENSE) file for details.
