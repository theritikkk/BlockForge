# Test and benchmark results

All results on this page come from one Linux machine, captured on 8 December 2026 from the current working tree:

| | |
|---|---|
| Host | AWS EC2 m7i-flex.large: 2 vCPU Intel Xeon Platinum 8488C |
| OS | Ubuntu 24.04, kernel 7.0.0-1021-aws |
| Disk | EBS gp3 root volume (`/dev/nvme0n1p1`), 3,000 IOPS baseline |
| Build | strict `-Werror`; benchmarks use the clang release build |

**How to read the numbers.** Each section is labelled with what it actually measures:

- **Disk**: files opened with `O_DIRECT`, so every I/O reaches the EBS volume. These are capped by the volume's 3,000 IOPS.
- **Disk + fsync**: buffered writes, but each measured operation waits for `fdatasync`.
- **Memory**: in-memory data structures, or files opened without `O_DIRECT` that the Linux page cache serves from RAM. These show CPU cost, not storage speed.

---

## Tests: 140 of 140 pass in 8 configurations

![Test matrix](images/screenshots/01-test-matrix.png)

Every combination of compiler (gcc, clang) and mode (debug, ASan + UBSan, TSan, release) builds with `-Werror` and passes all 24 suites. ASan and TSan runs matter most here: they show no memory errors and no data races in the lock-free rings, thread pool, RAID rebuild thread and concurrent snapshot tests.

![Per-suite results](images/screenshots/02-test-suites.png)

<details>
<summary>Full <code>make test</code> output (two long screenshots)</summary>

![make test output, part 1](images/screenshots/03a-test-output-part1.png)

![make test output, part 2](images/screenshots/03b-test-output-part2.png)

</details>

---

## Kernel module: `/dev/blockforge0` under fio

*Measures: the driver and `blk-mq` path. The device is RAM-backed.*

![Kernel module and fio](images/screenshots/04-kernel-module-fio.png)

| fio job (4 KiB, io_uring, `--direct=1`, QD 32 × 4 jobs, 15 s) | IOPS | Bandwidth | p50 latency | p99 latency |
|---|---:|---:|---:|---:|
| Random read | 702K | 2,743 MiB/s | 88 µs | 2,114 µs |
| Random write | 761K | 2,972 MiB/s | 80 µs | 2,114 µs |

The module loads on kernel 7.0, `bf_ctl version` reads its ABI and capability bits through the control device, and all 6 `test_kernel_client` tests pass against the live module. Because the data lives in `vzalloc` memory, these numbers show that the `blk-mq` queue setup (4 hardware queues × depth 64) and the per-segment copy path are efficient. They say nothing about disk speed. On a 2-vCPU machine with 128 I/Os in flight, the p99 mostly reflects CPU scheduling.

---

## Asynchronous I/O: `O_DIRECT` on EBS gp3

*Measures: disk.*

![IOPS by queue depth](images/diagrams/qd-scaling.svg)

![bench_async_io](images/screenshots/05-bench-async-io-odirect.png)

What the run shows:

- **Synchronous `pread` is stuck at ~1.6K IOPS** whatever the queue depth, because one thread can only have one I/O in flight. Average latency grows in step with queue depth (614 µs at QD 1, 39 ms at QD 64) because requests are simply waiting their turn.
- **io_uring reaches 2.8K IOPS at QD 1**, 1.7× sync, with 357 µs average latency against 614 µs. Fewer syscalls and no thread hand-off take a large share of the per-I/O overhead away.
- **From QD 4 on, io_uring is flat at ~3.0K.** That is the gp3 volume's provisioned IOPS, not a BlockForge limit.
- **The thread pool measured 6.5K at QD 4**, and the performance lab below shows 6.6K to 7K at QD 4 to 64. That is above the volume's 3K baseline while io_uring sits at exactly 3.0K, and it is not explained yet. Both backends use the same `O_DIRECT` file descriptor. Possible causes worth checking are EBS credit or instance-level burst behaving differently for the two submission patterns, or io_uring being paced by something the thread pool avoids. Each case also runs only 4,096 operations (one to two seconds), so repeat it on a longer run before quoting it.
- **Writes** follow the same shape: about 1.1K IOPS synchronous, 4.3K to 5.2K with io_uring at QD 4 to 16.

## Performance lab: block-size sweep

*Measures: disk, except the `PageCache_` rows, which mix userspace-cache hits with disk reads.*

![bench_perf_lab](images/screenshots/06-bench-perf-lab-odirect.png)

28 cases. Highlights:

- QD 1 4 KiB synchronous reads and writes all sit at ~1.6K IOPS with a ~740 µs median, which is the per-I/O round trip to EBS.
- Larger blocks trade IOPS for bandwidth: 1 MiB sequential reads give 143 MB/s at 143 IOPS.
- The thread-pool backend climbs from 2.1K IOPS at QD 1 to ~7K at QD 4 and holds ~6.6K to QD 64 (see the open question above), then drops to ~3K at QD 128 with 43 ms p99 latency.

---

## Userspace page cache

*Measures: disk, with cache hits served from memory.*

![bench_page_cache](images/screenshots/07-bench-page-cache-odirect.png)

| Policy | Hit ratio | IOPS | p50 latency | p99 latency |
|---|---:|---:|---:|---:|
| No cache (`O_DIRECT`) | none | 2,484 | 299 µs | 841 µs |
| LRU | 68.0% | 5,048 | 0.88 µs | 851 µs |
| Clock | 64.5% | 4,450 | 0.94 µs | 889 µs |

A 1 MiB cache (256 pages) in front of 8 MiB of data with a hotspot access pattern doubles IOPS. The median drops from 299 µs to under 1 µs because most reads are hits. The p99 stays near the disk's, because about a third of reads still miss. LRU beats Clock slightly on this workload since its exact recency ordering keeps the hot set better than Clock's one-bit approximation.

---

## Write-ahead log and integrity

![bench_wal and bench_integrity](images/screenshots/08-bench-wal-integrity.png)

![WAL commits per second](images/diagrams/wal-group-commit.svg)

| Workload | Measures | Ops/s | p50 | p99 |
|---|---|---:|---:|---:|
| Append, commit without sync | Memory | 76,277 | 12.9 µs | 18.9 µs |
| Commit + `fdatasync` every transaction | Disk + fsync | 452 | 1,771 µs | 4,386 µs |
| Group commit, one `fdatasync` per 16 | Disk + fsync | 4,191 | 13.1 µs | 3,821 µs |
| Recovery: 30,000 records scanned, 10,000 blocks redone | Memory | 0.54 s total | | |
| CRC32C hashing, 4 KiB blocks | Memory (CPU) | 397 MB/s | 9.8 µs per block | |
| Integrity device writes + CRC tags | Memory | 82,490 | 11.8 µs | 18.7 µs |
| Integrity device reads + verification | Memory | 88,866 | 11.1 µs | 16.3 µs |
| Self-healing round trip (detect, fetch from WAL, rewrite) | Memory | one repair | 33 µs | |

The durable rows are the important ones: **group commit makes durable commits 9.3× cheaper** by amortizing each ~2 ms `fdatasync` over 16 transactions. In the group-commit row, 15 of every 16 commits return in ~13 µs and the 16th waits for the sync, which is why p50 and p99 are so far apart.

CRC32C runs at about 0.4 GB/s because it is a portable table-driven implementation. Hardware CRC32C (SSE4.2 `crc32` or ARMv8 CRC instructions) would be several times faster and is an obvious next step.

---

## Crash recovery and schedulers

*Measures: memory. These benchmarks open their image files without `O_DIRECT`, so the Linux page cache absorbs the I/O.*

![bench_crash and bench_scheduler](images/screenshots/09-bench-crash-scheduler.png)

**Recovery time grows with log length.** Replaying 1,000 transactions took 24 ms, 5,000 took 133 ms, and 15,000 took 888 ms, so recovery cost per record rises as the log grows. Checkpointing more often bounds it.

**Schedulers** (2,000 requests, QD 64, 16 MiB device):

| Workload | FIFO p99 | Deadline p99 | SCAN p99 |
|---|---:|---:|---:|
| Sequential writes | 129 µs | 41 µs | 77 µs |
| Uniform random reads | 98 µs | 36 µs | 104 µs |
| Mixed 70% read / 30% write | 84 µs | 132 µs | 110 µs |

Because the device here is effectively RAM, these numbers mostly show each scheduler's own CPU cost. The scheduling benefits that matter on real media (seek reduction for SCAN, read-starvation protection for Deadline) need a slow device to show up and are not demonstrated by this run.

---

## Memory, concurrency and observability

*Measures: memory and CPU.*

![bench_memory, bench_concurrency and bench_observability](images/screenshots/10-bench-memory-concurrency-observability.png)

| Workload | Ops/s | Note |
|---|---:|---|
| `posix_memalign(4096)` + `free` | 11.3M | baseline |
| `bf_buffer_pool_alloc` + free | 14.4M | 1.3× faster than the baseline |
| `malloc(sizeof(bf_request_t))` + `free` | 19.9M | baseline |
| `bf_request_pool_alloc` + free | 13.5M | slower than glibc `malloc` for this small object |
| Lock-free SPSC ring, 1 producer / 1 consumer | 303M msgs | |
| Lock-free MPMC ring, 4 producers / 4 consumers | 31.0M msgs | 3.9× the mutex queue |
| Mutex queue, 4 producers / 4 consumers | 7.9M msgs | baseline |
| Histogram record | 58M | 17 ns each |
| Lock-free metric increment | 60M | 17 ns each |
| Prometheus text export | 10,000 exports | 9.5 µs each |

The request pool result is worth noting honestly: glibc's thread-local caches already make small `malloc` calls cheap, so the pool's advantage is predictable latency and no fragmentation, not raw speed.

---

## Screenshots not used

Older screenshots from before the benchmarks were switched to `O_DIRECT` showed ~1M IOPS for "disk" workloads. Those were page-cache hits, not disk I/O, and are deliberately left out of this documentation.
