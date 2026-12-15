#!/usr/bin/env python3
"""
Generate 4 publication-grade high-DPI benchmark & kernel profiling PNG charts
for the 4-member Systems Programming Final Project report and slides:
  1. ipc_semaphore_benchmark.png      (3-panel overview: Fast-Path, Ping-Pong, Contended)
  2. ipc_semaphore_speedup.png        (Speedup relative to System V)
  3. ipc_semaphore_user_vs_kernel.png (User CPU vs Kernel CPU time + RingBuf IPC throughput)
  4. ipc_semaphore_scaling.png        (Multi-process contention scaling: 2 -> 4 -> 8 -> 12 procs)
"""

import csv
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

LABELS = [
    "System V\n(semop)",
    "POSIX\nNamed\n(sem_open)",
    "POSIX\nUnnamed\n(sem_init)",
    "Custom\nFutex\n(SYS_futex)",
]
SHORT_LABELS = ["System V", "POSIX Named", "POSIX Unnamed", "Custom Futex"]
COLORS = ["#E76F51", "#2A9D8F", "#264653", "#3B82F6"]


def configure_style() -> None:
    plt.rcParams.update({
        "font.size": 9.5,
        "axes.titlesize": 11.5,
        "axes.titleweight": "bold",
        "axes.grid": True,
        "grid.alpha": 0.28,
        "axes.spines.top": False,
        "axes.spines.right": False,
    })


def load_results(csv_path: str) -> list[dict]:
    rows = []
    with open(csv_path, newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            rows.append({
                "backend": r["backend"],
                "uncont_ns": float(r["uncontended_ns_per_op"]),
                "uncont_mops": float(r["uncontended_mops"]),
                "user_ms": float(r.get("user_ms", 0.0)),
                "sys_ms": float(r.get("sys_ms", 0.0)),
                "pingpong_us": float(r["pingpong_us_per_rt"]),
                "contended_kops": float(r["contended_kops"]),
                "ringbuf_kmsg": float(r.get("ringbuf_kmsg", 0.0)),
            })
    return rows


def plot_overview_3panel(rows: list[dict], out_dir: str) -> str:
    n = len(rows)
    labels, colors = LABELS[:n], COLORS[:n]

    fig, axes = plt.subplots(1, 3, figsize=(16.0, 5.4), dpi=200)
    fig.suptitle(
        "Linux IPC Semaphore Performance Benchmark: System V vs. POSIX vs. Custom Futex",
        fontsize=14,
        fontweight="bold",
        y=0.98,
    )

    panels = [
        (
            [r["uncont_mops"] for r in rows],
            "Uncontended Fast-Path\n(Higher is Better)",
            "Throughput (Million ops / sec)",
            [f"{r['uncont_mops']:.1f} M/s\n({r['uncont_ns']:.0f} ns)" for r in rows],
            8.8,
        ),
        (
            [r["pingpong_us"] for r in rows],
            "Cross-Process Ping-Pong Latency\n(Lower is Better)",
            "Round-Trip Wakeup Latency (µs)",
            [f"{r['pingpong_us']:.2f} µs" for r in rows],
            9.0,
        ),
        (
            [r["contended_kops"] for r in rows],
            "4-Process Contended Mutex\n(Higher is Better)",
            "Throughput (Thousand ops / sec)",
            [f"{r['contended_kops']:.0f} K/s" for r in rows],
            9.0,
        ),
    ]

    for ax, (vals, title, ylabel, annotations, fsize) in zip(axes, panels):
        bars = ax.bar(labels, vals, color=colors, width=0.58, edgecolor="#222", linewidth=0.7)
        ax.set_title(title)
        ax.set_ylabel(ylabel)
        top = max(vals) if vals else 1.0
        ax.set_ylim(0, top * 1.24)
        for bar, txt in zip(bars, annotations):
            ax.text(
                bar.get_x() + bar.get_width() / 2.0,
                bar.get_height() + top * 0.025,
                txt,
                ha="center",
                va="bottom",
                fontsize=fsize,
                fontweight="bold",
            )

    plt.tight_layout(rect=[0, 0.02, 1, 0.92])
    out_path = os.path.join(out_dir, "ipc_semaphore_benchmark.png")
    plt.savefig(out_path)
    plt.close(fig)
    return out_path


def plot_speedup(rows: list[dict], out_dir: str) -> str:
    n = len(rows)
    short_labels, colors = SHORT_LABELS[:n], COLORS[:n]
    sysv_ns = rows[0]["uncont_ns"]
    speedups = [sysv_ns / r["uncont_ns"] for r in rows]

    fig, ax = plt.subplots(figsize=(8.6, 4.7), dpi=200)
    bars = ax.barh(
        short_labels[::-1],
        speedups[::-1],
        color=colors[::-1],
        height=0.55,
        edgecolor="#222",
        linewidth=0.7,
    )
    ax.set_title("Uncontended Fast-Path Speedup Relative to System V Semaphore", fontweight="bold")
    ax.set_xlabel("Speedup Factor (× faster than System V semop)")
    top = max(speedups) if speedups else 1.0
    ax.set_xlim(0, top * 1.22)
    for bar, sp in zip(bars, speedups[::-1]):
        ax.text(
            bar.get_width() + top * 0.02,
            bar.get_y() + bar.get_height() / 2.0,
            f"{sp:.1f}×",
            va="center",
            ha="left",
            fontsize=10,
            fontweight="bold",
        )
    plt.tight_layout()
    out_path = os.path.join(out_dir, "ipc_semaphore_speedup.png")
    plt.savefig(out_path)
    plt.close(fig)
    return out_path


def plot_cpu_and_ringbuf(rows: list[dict], out_dir: str) -> str:
    n = len(rows)
    labels, colors = LABELS[:n], COLORS[:n]

    fig, (ax_l, ax_r) = plt.subplots(1, 2, figsize=(13.5, 5.0), dpi=200)
    fig.suptitle(
        "Kernel Overhead Profiling (getrusage) & End-to-End Ring-Buffer IPC Throughput",
        fontsize=13,
        fontweight="bold",
        y=0.98,
    )

    u_ms = [r["user_ms"] for r in rows]
    s_ms = [r["sys_ms"] for r in rows]
    ax_l.bar(labels, u_ms, label="User-Space CPU (ms)", color="#2A9D8F", width=0.55, edgecolor="#222", linewidth=0.6)
    ax_l.bar(labels, s_ms, bottom=u_ms, label="Kernel-Space CPU (ms)", color="#E76F51", width=0.55, edgecolor="#222", linewidth=0.6)
    ax_l.set_title("CPU Time Split During Uncontended Loop\n(Lower Kernel Time = Zero-Syscall Fast Path)")
    ax_l.set_ylabel("CPU Time (ms)")
    ax_l.legend(loc="upper right")
    tot_cpu = [u + s for u, s in zip(u_ms, s_ms)]
    max_cpu = max(tot_cpu) if tot_cpu else 10.0
    ax_l.set_ylim(0, max_cpu * 1.25 if max_cpu > 0 else 10)
    for idx, (u, s) in enumerate(zip(u_ms, s_ms)):
        ax_l.text(idx, u + s + max_cpu * 0.025, f"sys: {s:.1f}ms", ha="center", va="bottom", fontsize=8.5, fontweight="bold")

    rb_vals = [r["ringbuf_kmsg"] for r in rows]
    bars_rb = ax_r.bar(labels, rb_vals, color=colors, width=0.55, edgecolor="#222", linewidth=0.7)
    ax_r.set_title("2-Producer / 2-Consumer Shared-Memory Ring Buffer\n(Higher is Better)")
    ax_r.set_ylabel("Message Throughput (Thousand msg / sec)")
    max_rb = max(rb_vals) if rb_vals else 10.0
    ax_r.set_ylim(0, max_rb * 1.24 if max_rb > 0 else 10)
    for bar, v in zip(bars_rb, rb_vals):
        ax_r.text(bar.get_x() + bar.get_width() / 2.0, bar.get_height() + max_rb * 0.025, f"{v:.0f} K/s", ha="center", va="bottom", fontsize=9, fontweight="bold")

    plt.tight_layout(rect=[0, 0.02, 1, 0.92])
    out_path = os.path.join(out_dir, "ipc_semaphore_user_vs_kernel.png")
    plt.savefig(out_path)
    plt.close(fig)
    return out_path


def plot_scaling(scaling_path: str, out_dir: str) -> str | None:
    if not os.path.exists(scaling_path):
        return None
    srows = []
    with open(scaling_path, newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            srows.append({
                "backend": r["backend"],
                "vals": [float(r["p2_kops"]), float(r["p4_kops"]), float(r["p8_kops"]), float(r["p12_kops"])],
            })

    procs_x = [2, 4, 8, 12]
    markers = ["o", "s", "^", "D"]
    fig, ax = plt.subplots(figsize=(9.2, 5.0), dpi=200)
    for idx, sr in enumerate(srows):
        ax.plot(
            procs_x,
            sr["vals"],
            marker=markers[idx % len(markers)],
            linewidth=2.4,
            markersize=7.5,
            color=COLORS[idx % len(COLORS)],
            label=SHORT_LABELS[idx % len(SHORT_LABELS)],
        )
    ax.set_title("Multi-Process Contention Scaling (2 → 4 → 8 → 12 Concurrent Processes)", fontweight="bold")
    ax.set_xlabel("Number of Competing Processes")
    ax.set_ylabel("Aggregate Throughput (Thousand ops / sec)")
    ax.set_xticks(procs_x)
    ax.legend(loc="best", frameon=True)
    plt.tight_layout()
    out_path = os.path.join(out_dir, "ipc_semaphore_scaling.png")
    plt.savefig(out_path)
    plt.close(fig)
    return out_path


def main() -> None:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <results.csv> <output_dir> [scaling.csv]")
        sys.exit(1)

    csv_path = sys.argv[1]
    out_dir = sys.argv[2]
    scaling_path = sys.argv[3] if len(sys.argv) > 3 else os.path.join(out_dir, "scaling.csv")
    os.makedirs(out_dir, exist_ok=True)

    configure_style()
    rows = load_results(csv_path)

    generated = [
        plot_overview_3panel(rows, out_dir),
        plot_speedup(rows, out_dir),
        plot_cpu_and_ringbuf(rows, out_dir),
    ]
    scaling_chart = plot_scaling(scaling_path, out_dir)
    if scaling_chart:
        generated.append(scaling_chart)

    print("Generated charts:")
    for path in generated:
        print(f"  - {path}")


if __name__ == "__main__":
    main()
