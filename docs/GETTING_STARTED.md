# Getting started

This page shows how to build BlockForge, run its tests and benchmarks, try the CLI tools, and load the kernel module.

## Requirements

| | Linux (full feature set) | macOS (development) |
|---|---|---|
| Compiler | GCC 11+ or Clang 14+ | Apple Clang |
| Build tool | GNU Make | GNU Make |
| `io_uring` backend | Yes (kernel 5.1+) | Falls back to the thread pool |
| Direct I/O | `O_DIRECT` | `F_NOCACHE` |
| Kernel module | Needs headers: `sudo apt install linux-headers-$(uname -r)` | Not available |

Tested on Ubuntu 24.04 with kernels 6.8 and 7.0, and on macOS.

## Build and test

```bash
make debug      # -O0 -g3, the default
make test       # builds everything and runs all 24 test suites
```

Other build modes, each with `-Werror` and the strict warning set (`-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow` and more):

```bash
make release    # -O2
make asan       # AddressSanitizer + UndefinedBehaviorSanitizer
make tsan       # ThreadSanitizer
make clean
```

`make test` uses the debug build by default. To run the suites under another mode or compiler, pass `BUILD_TYPE` and `CC`:

```bash
make test BUILD_TYPE=asan CC=clang
make test BUILD_TYPE=tsan CC=gcc
```

Running that for gcc and clang × `debug`, `asan`, `tsan` and `release` reproduces the 8-configuration matrix in the [results](RESULTS.md). Run `make clean` between configurations: objects go to `build/<mode>/` but every mode shares `bin/`, and the object folder does not separate compilers.

A passing run ends every suite like this:

```
==================================================
Test Suite: Write-Ahead Log (WAL) & ARIES Recovery Tests
Executed:   5
Passed:     5
Failed:     0
==================================================
```

## Run the benchmarks

```bash
make bench              # release build, then every program in benchmarks/
./bin/bench_async_io    # or run one at a time
make lab                # quick pass of the performance lab
```

The async I/O, page-cache and performance-lab benchmarks open their files with `O_DIRECT` (through `benchmarks/bench_common.h`), so they measure the disk. They print the I/O mode in their header. If the filesystem refuses `O_DIRECT` (for example `tmpfs`), they fall back to buffered I/O and say so. Run them from a directory on a real disk, not `/tmp` if `/tmp` is `tmpfs`.

## Try the CLI tools

All tools are built into `bin/` by `make`.

| Tool | Try | What you see |
|---|---|---|
| `bf_raid` | `./bin/bf_raid demo` | Builds an array, fails disks, serves degraded reads, rebuilds and scrubs |
| `bf_raid` | `./bin/bf_raid create 6 6 128` | A 6-disk RAID 6 with 128 KiB chunks and its layout |
| `bf_snapshot` | `./bin/bf_snapshot demo` | Thin overcommit, snapshots, clones and rollback, step by step |
| `bf_nvme_of` | `./bin/bf_nvme_of target` then, in a second terminal, `./bin/bf_nvme_of connect` | An NVMe/TCP target on 127.0.0.1:4420 and an initiator doing the handshake and test I/O |
| `bf_nvme_emu` | `./bin/bf_nvme_emu zone report` | ZNS zone descriptors from the emulated controller |
| `bf_nvme_audit` | `./bin/bf_nvme_audit --dma` | PRP vs SGL mapping for 4 KiB to 1 MiB transfers |
| `bf_kernel_inspect` | `./bin/bf_kernel_inspect --trace` | A traced I/O from VFS through `bio`, `blk-mq` and NVMe SQE/CQE |
| `bf_server` | `./bin/bf_server --workers 4 --json` | The daemon skeleton: structured logs, signal handling, graceful shutdown |
| `bf_stress` | `./bin/bf_stress` | Multi-threaded stress run with throughput summary |
| `bf_fuzz` | `./bin/bf_fuzz` | Mutation fuzzing of WAL records and other targets |

Run any tool with `help` or `--help` for its full options.

## Load the kernel module (Linux)

```bash
cd kernel
make            # builds blockforge_mod.ko against /lib/modules/$(uname -r)/build
make load       # insmod, then makes /dev/blockforge_ctrl and /dev/blockforge0 accessible
make status     # shows the module and both device nodes
```

Then, from the repository root:

```bash
sudo ./bin/bf_ctl version          # driver name, version, ABI revision, capabilities
sudo ./bin/bf_ctl status           # uptime and I/O counters
sudo ./bin/test_kernel_client      # the user/kernel ABI tests against the live module
lsblk /dev/blockforge0             # 64 MiB disk, 4096-byte physical sectors
```

Benchmark the block device with fio:

```bash
sudo fio --name=rr --filename=/dev/blockforge0 --rw=randread --bs=4k \
  --iodepth=32 --numjobs=4 --ioengine=io_uring --direct=1 --runtime=15 \
  --time_based --group_reporting
```

Unload when finished:

```bash
cd kernel && make unload
```

The device is backed by RAM, so its contents disappear on unload.

## Where to go next

- [Architecture](ARCHITECTURE.md) explains what each subsystem does and how they fit.
- [Results](RESULTS.md) shows the measured numbers with screenshots.
