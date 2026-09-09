# BlockForge

**A High-Performance Linux Storage and Block I/O Engine**

BlockForge is a production-grade Linux systems project designed to explore and implement modern storage architecture, block layer mechanisms, concurrency primitives, crash consistency, and kernel/userspace interfaces in C17.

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
- [ ] **Phase 19 — Hardened Testing**: Stress suites, fuzzing, concurrency race tests under ASan/TSan.
- [ ] **Phase 20 — Documentation**: Comprehensive whitepapers documenting implementation and measurements.
- [ ] **Phase 21 — Final Resume Project**: Defensible, measurement-backed resume bullets.

---

## License

This project is licensed under the MIT License - see the [LICENSE](LICENSE) file for details.
