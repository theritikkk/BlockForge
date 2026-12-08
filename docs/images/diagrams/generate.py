"""Generate the hand-laid-out SVG diagrams for BlockForge docs.

Usage: python3 make_svgs.py <out_dir>
"""
import sys
from html import escape

OUT = sys.argv[1]
FONT = "Figtree, 'Segoe UI', Helvetica, Arial, sans-serif"
INK = "#14181f"
MUTED = "#5b6472"
RED, BLUE, AMBER, GREEN, GREY = "#e6261f", "#0a5cff", "#ffb400", "#00a05a", "#8a94a3"
TINT = {RED: "#fdeceb", BLUE: "#e8f0ff", AMBER: "#fff6dc", GREEN: "#e3f6ec", GREY: "#f1f3f6"}


def head(w, h, label):
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" '
            f'role="img" aria-label="{escape(label)}" font-family="{FONT}">\n'
            f'<defs><marker id="ah" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">'
            f'<path d="M0,0 L10,5 L0,10 z" fill="{INK}"/></marker></defs>\n'
            f'<rect width="{w}" height="{h}" rx="14" fill="#ffffff"/>\n')


def box(x, y, w, h, title, lines=(), color=GREY, title_size=14, fill=None, rx=8):
    f = fill or TINT[color]
    s = f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{f}" stroke="{color}" stroke-width="1.6"/>\n'
    s += f'<text x="{x + 12}" y="{y + 22}" font-size="{title_size}" font-weight="700" fill="{INK}">{escape(title)}</text>\n'
    for i, ln in enumerate(lines):
        s += f'<text x="{x + 12}" y="{y + 42 + i * 17}" font-size="12.5" fill="{MUTED}">{escape(ln)}</text>\n'
    return s


def text(x, y, t, size=12.5, color=MUTED, weight=400, anchor="start"):
    return (f'<text x="{x}" y="{y}" font-size="{size}" font-weight="{weight}" fill="{color}" '
            f'text-anchor="{anchor}" paint-order="stroke" stroke="#ffffff" stroke-width="3" stroke-linejoin="round">{escape(t)}</text>\n')


def arrow(x1, y1, x2, y2, label=None, lx=None, ly=None, dashed=False):
    d = ' stroke-dasharray="5 4"' if dashed else ""
    s = f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{INK}" stroke-width="1.5"{d} marker-end="url(#ah)"/>\n'
    if label:
        s += text(lx if lx is not None else x1 + 6, ly if ly is not None else (y1 + y2) / 2 + 4, label, 11.5)
    return s


# ---------------------------------------------------------------- architecture
def architecture():
    W, H = 1040, 860
    s = head(W, H, "BlockForge architecture: user-space library components over a block-device interface, "
                   "file and io_uring backends, and a separate Linux kernel module")
    # consumers
    s += box(20, 20, 1000, 62, "Consumers", ["CLI tools: bf_ctl, bf_bdev, bf_raid, bf_snapshot, bf_nvme_of, bf_server, bf_stress, bf_fuzz   ·   24 test suites   ·   10 benchmark programs"], GREY)
    s += arrow(520, 82, 520, 112, "link against libblockforge.a", 530, 101)
    # library container
    s += f'<rect x="20" y="112" width="1000" height="388" rx="12" fill="none" stroke="{INK}" stroke-width="1.4" stroke-dasharray="2 0"/>\n'
    s += text(36, 136, "libblockforge.a  (user space, C17)", 15, INK, 700)
    # column 1 request path (blue)
    cx = [36, 364, 692]
    cw = 312
    s += text(cx[0], 164, "Request path", 13, BLUE, 700)
    s += box(cx[0], 172, cw, 62, "Request pool + request queue", ["bf_request_t: queued → in flight → completed"], BLUE)
    s += box(cx[0], 246, cw, 62, "Engine", ["bf_engine_submit / process / reap / cancel_all"], BLUE)
    s += box(cx[0], 320, cw, 62, "I/O scheduler", ["FIFO · Deadline (read/write expiry) · SCAN"], BLUE)
    s += arrow(cx[0] + 156, 234, cx[0] + 156, 246)
    s += arrow(cx[0] + 156, 308, cx[0] + 156, 320)
    # column 2 data services (red)
    s += text(cx[1], 164, "Durability and caching", 13, RED, 700)
    s += box(cx[1], 172, cw, 62, "Page cache (4 KiB pages)", ["hash lookup · LRU or Clock · dirty writeback"], RED)
    s += box(cx[1], 246, cw, 62, "Write-ahead log", ["LSN records · CRC32C · group commit · checkpoint"], RED)
    s += box(cx[1], 320, cw, 62, "Recovery and integrity", ["analysis + redo replay · fsck · CRC32C tags · heal"], RED)
    # column 3 storage features (green)
    s += text(cx[2], 164, "Storage features", 13, GREEN, 700)
    s += box(cx[2], 172, cw, 62, "Software RAID 0 / 1 / 5 / 6", ["GF(2^8) P+Q parity · degraded reads · rebuild"], GREEN)
    s += box(cx[2], 246, cw, 62, "Thin pool, snapshots, clones", ["refcounted blocks · CoW · rollback · CBT diff"], GREEN)
    s += box(cx[2], 320, cw, 62, "NVMe-oF / TCP", ["PDU framing · target daemon · initiator · ZNS ns"], GREEN)
    # cross-cutting row (amber)
    s += text(36, 412, "Shared building blocks", 13, "#9a6b00", 700)
    names = [("Memory", "buffer pool · slab · aligned alloc"),
             ("Concurrency", "SPSC/MPMC rings · thread pool"),
             ("Observability", "histograms · Prometheus /metrics"),
             ("Production", "logging · argparse · signals")]
    bw = (1000 - 32 - 3 * 12) / 4
    for i, (t, l) in enumerate(names):
        s += box(36 + i * (bw + 12), 420, bw, 62, t, [l], AMBER)
    # device interface
    s += arrow(520, 500, 520, 528)
    s += box(20, 528, 1000, 56, "Block-device interface  ·  bf_block_device_t", ["read_blocks · write_blocks · flush.  RAID, thin volumes, snapshots, integrity and fault devices all implement it, so they can stack."], INK and GREY)
    s += arrow(260, 584, 260, 612)
    s += arrow(780, 584, 780, 612)
    s += box(20, 612, 490, 62, "File backend", ["pread / pwrite / fdatasync, optional O_DIRECT (F_NOCACHE on macOS)"], GREY)
    s += box(530, 612, 490, 62, "Async I/O engine", ["sync · lock-free thread pool · native io_uring (Linux)"], GREY)
    # kernel boundary
    s += f'<line x1="20" y1="700" x2="1020" y2="700" stroke="{INK}" stroke-width="1.4" stroke-dasharray="7 5"/>\n'
    s += text(1012, 694, "user space", 11.5, MUTED, 400, "end")
    s += text(1012, 716, "Linux kernel", 11.5, MUTED, 400, "end")
    s += arrow(260, 674, 260, 730)
    s += arrow(780, 674, 520, 730)
    s += box(20, 730, 640, 110, "Linux storage stack", ["VFS → page cache (skipped by O_DIRECT) → blk-mq → NVMe driver", "→ SSD / EBS gp3 volume"], GREY)
    s += box(680, 730, 340, 110, "blockforge_mod.ko", ["/dev/blockforge_ctrl: ioctl + sysfs", "/dev/blockforge0: blk-mq disk,", "4 hw queues × depth 64, RAM-backed"], BLUE)
    return s + "</svg>\n"


# ---------------------------------------------------------------- device stack
def device_stack():
    W, H = 760, 520
    s = head(W, H, "Block devices stack like decorators: each layer implements bf_block_device_t and wraps the one below")
    layers = [
        ("Thin volume · snapshot · clone", "maps virtual LBAs to refcounted pool blocks, copies on write", GREEN),
        ("RAID-5 / RAID-6 array", "stripes chunks, computes P (XOR) and Q (GF(2^8)) parity", GREEN),
        ("Integrity device", "adds CRC32C tag per block; on mismatch asks the WAL healer", RED),
        ("Fault device", "fails, drops, corrupts or tears writes on cue", AMBER),
        ("File backend", "pread / pwrite on an image file, O_DIRECT optional", GREY),
    ]
    y = 24
    for i, (t, l, c) in enumerate(layers):
        s += box(40, y, 520, 64, t, [l], c)
        if i < len(layers) - 1:
            s += arrow(300, y + 64, 300, y + 88)
        y += 88
    s += text(300, y + 22, "disk or image file", 13, INK, 700, "middle")
    # right side caption bracket
    s += f'<path d="M585 30 h14 v410 h-14" fill="none" stroke="{INK}" stroke-width="1.3"/>\n'
    s += text(612, 220, "same interface", 13, INK, 700)
    s += text(612, 238, "at every layer:", 12.5)
    s += text(612, 262, "read_blocks()", 12.5, BLUE)
    s += text(612, 280, "write_blocks()", 12.5, BLUE)
    s += text(612, 298, "flush()", 12.5, BLUE)
    return s + "</svg>\n"


# ---------------------------------------------------------------- QD chart
def qd_chart():
    data = {
        "sync": [1628.1, 1615.1, 1603.2, 1631.0],
        "thread pool": [1581.4, 6455.0, 3737.1, 2978.3],
        "io_uring": [2800.0, 3234.6, 3000.5, 3000.9],
    }
    colors = {"sync": GREY, "thread pool": AMBER, "io_uring": BLUE}
    qds = [1, 4, 16, 64]
    W, H = 860, 420
    L, R, T, B = 70, 30, 50, 70
    pw, ph = W - L - R, H - T - B
    ymax = 7000
    s = head(W, H, "4 KiB random read IOPS by queue depth with O_DIRECT on EBS gp3; io_uring levels off near the 3000 IOPS volume limit")
    s += text(L, 30, "4 KiB random reads, O_DIRECT, EBS gp3 (IOPS)", 14, INK, 700)
    for v in range(0, ymax + 1, 1000):
        y = T + ph - v / ymax * ph
        s += f'<line x1="{L}" y1="{y:.1f}" x2="{W - R}" y2="{y:.1f}" stroke="#e3e6eb" stroke-width="1"/>\n'
        s += text(L - 8, y + 4, f"{v:,}", 11.5, MUTED, 400, "end")
    y3 = T + ph - 3000 / ymax * ph
    s += f'<line x1="{L}" y1="{y3:.1f}" x2="{W - R}" y2="{y3:.1f}" stroke="{RED}" stroke-width="1.6" stroke-dasharray="6 4"/>\n'
    ya = T + ph - 4700 / ymax * ph
    s += f'<line x1="{W - R - 60}" y1="{ya + 6:.1f}" x2="{W - R - 60}" y2="{y3:.1f}" stroke="{RED}" stroke-width="1.2"/>\n'
    s += text(W - R - 4, ya, "EBS gp3 baseline: 3,000 IOPS", 12, RED, 700, "end")
    gw = pw / len(qds)
    bw = 46
    for gi, qd in enumerate(qds):
        gx = L + gi * gw + gw / 2
        for si, (name, vals) in enumerate(data.items()):
            v = vals[gi]
            x = gx + (si - 1) * (bw + 6) - bw / 2
            h = v / ymax * ph
            s += f'<rect x="{x:.1f}" y="{T + ph - h:.1f}" width="{bw}" height="{h:.1f}" fill="{colors[name]}" rx="2"/>\n'
            s += text(x + bw / 2, T + ph - h - 6, f"{v / 1000:.1f}k", 11.5, INK, 600, "middle")
        s += text(gx, T + ph + 20, f"QD {qd}", 12.5, INK, 600, "middle")
    lx = L
    for name in data:
        s += f'<rect x="{lx}" y="{H - 26}" width="12" height="12" fill="{colors[name]}" rx="2"/>\n'
        s += text(lx + 18, H - 16, name, 12.5, INK)
        lx += 120
    return s + "</svg>\n"


# ---------------------------------------------------------------- WAL chart
def wal_chart():
    rows = [("Durable commit, fdatasync each tx", 451.61, RED),
            ("Group commit, 1 fdatasync per 16 tx", 4191.35, BLUE),
            ("Async append, no fdatasync", 76277.48, GREY)]
    W, H = 860, 230
    L, R = 300, 160
    s = head(W, H, "WAL commit throughput: group commit gives about 9.3 times the durable commits per second of one fdatasync per transaction")
    s += text(24, 32, "WAL commits per second (4 KiB payload, log scale)", 14, INK, 700)
    import math
    lo, hi = math.log10(100), math.log10(100000)
    pw = W - L - R
    for i, (name, v, c) in enumerate(rows):
        y = 58 + i * 52
        w = (math.log10(v) - lo) / (hi - lo) * pw
        s += text(24, y + 22, name, 13, INK)
        s += f'<rect x="{L}" y="{y + 6}" width="{w:.1f}" height="24" fill="{c}" rx="3"/>\n'
        s += text(L + w + 8, y + 23, f"{v:,.0f}", 13, INK, 700)
    for v in (100, 1000, 10000, 100000):
        x = L + (math.log10(v) - lo) / (hi - lo) * pw
        s += f'<line x1="{x:.1f}" y1="56" x2="{x:.1f}" y2="{H - 26}" stroke="#e3e6eb"/>\n'
        s += text(x, H - 10, f"{v:,}", 11.5, MUTED, 400, "middle")
    return s + "</svg>\n"


for name, fn in [("architecture", architecture), ("device-stack", device_stack),
                 ("qd-scaling", qd_chart), ("wal-group-commit", wal_chart)]:
    with open(f"{OUT}/{name}.svg", "w") as f:
        f.write(fn())
    print("wrote", name)
