# Architectural Whitepaper: Production Systems Engineering, Signal Handling & Operability

## 1. Executive Summary & Problem Context

In high-throughput systems software, an engine's core algorithms (such as lock-free rings, page caches, and NVMe driver bindings) only account for half of an enterprise storage solution. The other half is **production engineering and operability**:
- How does the system behave when a container orchestrator sends a `SIGTERM`?
- Does an unexpected `kill` corrupt dirty pages in the userspace cache or leave the Write-Ahead Log torn?
- Are telemetry events emitted as unparseable plaintext strings or machine-readable JSON logs with microsecond-accurate UTC timestamps?
- Can administrators configure worker thread counts, queue depths, and log levels via POSIX-compliant CLI flags?

**Phase 18** equips BlockForge with enterprise-grade production infrastructure:
1. **Async-Signal-Safe Signal Trapping**: Trapping `SIGINT`, `SIGTERM`, `SIGHUP`, and safely ignoring `SIGPIPE`.
2. **Self-Pipe Event Trick**: Bridging kernel asynchronous signals into synchronous file descriptor notifications compatible with `select()`, `poll()`, `epoll()`, and `io_uring`.
3. **Graceful Shutdown State Machine**: Prioritized, multi-stage cleanup pipeline that halts admissions, drains in-flight I/O rings, flushes dirty caches and the WAL, and unregisters device nodes.
4. **Structured JSON & ANSI Logging**: High-performance, lock-protected logging with microsecond timestamps and runtime level filtering.
5. **POSIX CLI Argument Parser**: Zero-dependency command-line parsing supporting short flags, combined options, typed values, and subcommands.

---

## 2. Async-Signal Safety & The Self-Pipe Architecture

### 2.1 The Deadlock Trap of Naive Signal Handlers
When the Linux kernel delivers a signal (such as `SIGINT` or `SIGTERM`), it interrupts thread execution at an arbitrary CPU instruction. If the thread was currently holding a memory allocator mutex inside `malloc()` or an internal libc lock inside `printf()`:
- Calling `printf()` or `malloc()` inside the signal handler will attempt to acquire the **same lock**.
- The thread deadlocks with itself!
- POSIX defines a strict whitelist of **async-signal-safe functions** (e.g. `write()`, `sigaction()`, `close()`). Functions like `printf()`, `malloc()`, `exit()`, and `pthread_mutex_lock()` are strictly prohibited in signal contexts.

### 2.2 The Self-Pipe Notification Pattern
To bridge signals safely into the storage engine's main event loops, BlockForge employs the **Self-Pipe Trick**:

```
+-------------------------------------------------------------------------------+
|                             Kernel Space                                      |
|                                                                               |
|  OS Signal (SIGINT / SIGTERM)                                                 |
+-------------------------------------------------------------------------------+
        | Interrupts thread
        v
+-------------------------------------------------------------------------------+
|  sig_handler(signum) [Async-Signal-Safe]                                      |
|                                                                               |
|  1. g_shutdown_requested = 1; (atomic write)                                  |
|  2. write(signal_pipe[1], &signum, 1); [ASYNC-SIGNAL-SAFE SYSCALL]            |
+-------------------------------------------------------------------------------+
        | Writes 1 byte to pipe
        v
+-------------------------------------------------------------------------------+
|                             User Space Event Loop                             |
|                                                                               |
|  poll(fds = [signal_pipe[0], io_uring_fd], timeout_ms = 50)                  |
|                                                                               |
|  - poll() wakes up synchronously on POLLIN event from signal_pipe[0]          |
|  - Storage engine initiates orderly, clean shutdown outside signal context!   |
+-------------------------------------------------------------------------------+
```

Both ends of the pipe are initialized in non-blocking mode (`O_NONBLOCK`). When a signal fires:
1. The signal handler performs a non-blocking 1-byte `write()`.
2. Any thread polling `signal_pipe[0]` wakes up instantly without busy-waiting.
3. The actual cleanup logic runs in regular thread context where mutexes, cache writebacks, and logging are completely safe!

---

## 3. Graceful Teardown State Machine

When a storage engine terminates abruptly, outstanding dirty cache pages are lost, resulting in silent data corruption. BlockForge implements a **Prioritized 3-Stage Teardown Pipeline**:

```mermaid
stateDiagram-v2
    [*] --> RUNNING
    
    RUNNING --> SHUTDOWN_TRIGGERED : SIGINT / SIGTERM / Timeout
    
    SHUTDOWN_TRIGGERED --> STAGE_1_QUIESCE : Priority HIGH (100)
    note right of STAGE_1_QUIESCE
        - Reject incoming submissions (BF_ERR_BUSY)
        - Stop dispatching new requests
        - Drain active in-flight hardware queue rings
    end note

    STAGE_1_QUIESCE --> STAGE_2_SYNC : Priority NORMAL (50)
    note right of STAGE_2_SYNC
        - Evict & flush dirty pages from Page Cache
        - Append WAL shutdown checkpoint record
        - Issue fdatasync() / blkdev_flush()
    end note

    STAGE_2_SYNC --> STAGE_3_RELEASE : Priority LOW (10)
    note right of STAGE_3_RELEASE
        - Close /dev/blockforge0 or file descriptors
        - Free aligned buffer pools & DMA memory
        - Flush structured logs and close file sinks
    end note

    STAGE_3_RELEASE --> [*] : Exit 0
```

### Prioritized Callback Registration API
```c
bf_signal_register_cleanup(cleanup_prio_high_quiesce,  ctx, BF_SHUTDOWN_PRIO_HIGH);
bf_signal_register_cleanup(cleanup_prio_normal_flush, ctx, BF_SHUTDOWN_PRIO_NORMAL);
bf_signal_register_cleanup(cleanup_prio_low_release,  ctx, BF_SHUTDOWN_PRIO_LOW);
```

---

## 4. High-Performance Structured Logging

BlockForge provides a zero-dependency structured logging subsystem supporting dual operational modalities:
1. **Interactive Console Mode (ANSI Colored Text)**: Human operators inspect timestamps, severity levels, subsystem modules, and file locations:
   ```
   [2026-09-10 01:28:45.123456] [INFO ] [server] (bf_server.c:120): BlockForge Storage Engine v2.0.0 initializing...
   [2026-09-10 01:28:45.124501] [WARN ] [server] (bf_server.c:185): Shutdown signal received! Commencing graceful teardown pipeline...
   ```
2. **Production Machine Mode (Structured JSON)**: In automated cloud deployments (Kubernetes, AWS CloudWatch, Datadog), logs are emitted as strict single-line JSON objects:
   ```json
   {"timestamp":"2026-09-10T01:28:45.123456Z","level":"INFO","module":"server","file":"bf_server.c","line":120,"msg":"BlockForge Storage Engine v2.0.0 initializing..."}
   ```

### Performance Characteristics
- **Microsecond Precision**: Captured via `clock_gettime(CLOCK_REALTIME)` using UTC time.
- **Dynamic Filtering**: Severity levels (`TRACE` $\to$ `DEBUG` $\to$ `INFO` $\to$ `WARN` $\to$ `ERROR` $\to$ `FATAL`) can be changed on the fly via `bf_log_set_level()`.
- **String Escaping**: Special characters (`"`, `\n`, `\t`, `\`) are safely escaped in JSON mode to prevent log injection vulnerabilities.

---

## 5. POSIX CLI Argument Parser

BlockForge incorporates a lightweight, robust argument parser (`bf_argparser_t`) designed to parse command-line arguments according to POSIX.1-2017 utility syntax conventions:
- **Short Flags**: `-v`, `-c <path>`, `-w 8`
- **Combined Short Flags**: `-jvd` (combining `--json`, `--verbose`, `--daemon`)
- **Long Options**: `--config <path>`, `--workers=8`, `--timeout=60`
- **Type Checking**: Validates integer bounds (`strtoll`), float precision (`strtod`), and reports user-friendly error messages upon invalid formats.
- **Subcommand Routing**: Transparently routes commands (`server`, `bench`, `status`).

```bash
$ ./bin/bf_server --help
Usage: bf_server [OPTIONS] [SUBCOMMAND]

BlockForge Production Storage Engine Daemon

Options:
  -h, --help                  Print this help message and exit
  -V, --version               Print version information and exit
  -c, --config <string>       Path to server configuration file
  -l, --log-level <string>    Minimum log level (trace, debug, info, warn, error)
  -j, --json                  Output structured JSON log entries
  -w, --workers <int>         Number of concurrent worker threads (default: 4)
  -q, --queue-depth <int>     Hardware queue submission depth (default: 64)
  -t, --timeout <int>         Simulated run timeout in seconds (0 = run forever)
  -d, --daemon                Run as background storage daemon
```
