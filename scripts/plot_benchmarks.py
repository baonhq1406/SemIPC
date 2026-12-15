#!/usr/bin/env python3
"""
Generate 3 publication-grade high-DPI benchmark charts for the 3 standard IPC
Semaphore backends on NetBSD 11.0 (System V, POSIX Named, POSIX Unnamed):
  1. ipc_semaphore_benchmark.png      (3-panel: Fast-Path, Ping-Pong, 4P Contended)
  2. ipc_semaphore_user_vs_kernel.png (getrusage CPU time + 2P/2C Ring-Buffer IPC)
  3. ipc_semaphore_scaling.png        (Multi-process contention scaling: 2 -> 12 procs)
"""

import argparse
import csv
import os

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

LABELS_MULTI = [
    "System V\n(semget/semop)",
    "POSIX Named\n(sem_open)",
    "POSIX Unnamed\n(sem_init pshared=1)",
]
LABELS_SHORT = ["System V", "POSIX Named", "POSIX Unnamed"]
COLORS = ["#C51F2A", "#2A9D8F", "#1E3A7B"]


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


def plot_overview_3panel(rows: list[dict], out_dir: str, os_label: str) -> str:
    n = len(rows)
    labels, colors = LABELS_MULTI[:n], COLORS[:n]

    fig, axes = plt.subplots(1, 3, figsize=(15.2, 5.2), dpi=200)
    fig.suptitle(
        f"{os_label} IPC Semaphore Benchmark: System V vs. POSIX Named vs. POSIX Unnamed",
        fontsize=13.5,
        fontweight="bold",
        y=0.98,
    )

    panels = [
        (
            [r["uncont_mops"] for r in rows],
            "Uncontended Fast-Path\n(Higher is Better)",
            "Throughput (Million ops / sec)",
            [f"{r['uncont_mops']:.2f} M/s\n({r['uncont_ns']:.0f} ns)" for r in rows],
        ),
        (
            [r["pingpong_us"] for r in rows],
            "Cross-Process Ping-Pong Latency\n(Lower is Better)",
            "Round-Trip Wakeup Latency (µs)",
            [f"{r['pingpong_us']:.2f} µs" for r in rows],
        ),
        (
            [r["contended_kops"] for r in rows],
            "4-Process Contended Mutex\n(Higher is Better)",
            "Throughput (Thousand ops / sec)",
            [f"{r['contended_kops']:.0f} K/s" for r in rows],
        ),
    ]

    for ax, (vals, title, ylabel, annotations) in zip(axes, panels):
        bars = ax.bar(labels, vals, color=colors, width=0.52, edgecolor="#222", linewidth=0.7)
        ax.set_title(title)
        ax.set_ylabel(ylabel)
        top = max(vals) if vals else 1.0
        ax.set_ylim(0, top * 1.25)
        for bar, txt in zip(bars, annotations):
            ax.text(
                bar.get_x() + bar.get_width() / 2.0,
                bar.get_height() + top * 0.028,
                txt,
                ha="center",
                va="bottom",
                fontsize=9.2,
                fontweight="bold",
            )

    plt.tight_layout(rect=[0, 0.02, 1, 0.92])
    out_path = os.path.join(out_dir, "ipc_semaphore_benchmark.png")
    plt.savefig(out_path)
    plt.close(fig)
    return out_path


def plot_cpu_and_ringbuf(rows: list[dict], out_dir: str, os_label: str) -> str:
    n = len(rows)
    labels, colors = LABELS_MULTI[:n], COLORS[:n]

    fig, (ax_l, ax_r) = plt.subplots(1, 2, figsize=(13.2, 5.0), dpi=200)
    fig.suptitle(
        f"{os_label} Kernel CPU Time (getrusage) & 2P/2C Ring-Buffer Throughput",
        fontsize=13,
        fontweight="bold",
        y=0.98,
    )

    u_ms = [r["user_ms"] for r in rows]
    s_ms = [r["sys_ms"] for r in rows]
    ax_l.bar(labels, u_ms, label="User-Space CPU (ms)", color="#2A9D8F", width=0.48, edgecolor="#222", linewidth=0.6)
    ax_l.bar(labels, s_ms, bottom=u_ms, label="Kernel-Space CPU (ms)", color="#C51F2A", width=0.48, edgecolor="#222", linewidth=0.6)
    ax_l.set_title("Kernel CPU Overhead (30,000 wait+post)\n(Lower is Better)")
    ax_l.set_ylabel("CPU Time (ms)")
    ax_l.legend(loc="upper right")
    tot = [u + s for u, s in zip(u_ms, s_ms)]
    max_cpu = max(tot) if tot else 10.0
    ax_l.set_ylim(0, max_cpu * 1.25)
    for idx, (u, s) in enumerate(zip(u_ms, s_ms)):
        ax_l.text(idx, u + s + max_cpu * 0.028, f"sys: {s:.1f} ms", ha="center", va="bottom", fontsize=9.2, fontweight="bold")

    rb_vals = [r["ringbuf_kmsg"] for r in rows]
    bars_rb = ax_r.bar(labels, rb_vals, color=colors, width=0.48, edgecolor="#222", linewidth=0.7)
    ax_r.set_title("2-Producer / 2-Consumer SHM Ring Buffer\n(Higher is Better)")
    ax_r.set_ylabel("Throughput (Thousand msg / sec)")
    max_rb = max(rb_vals) if rb_vals else 10.0
    ax_r.set_ylim(0, max_rb * 1.24)
    for bar, v in zip(bars_rb, rb_vals):
        ax_r.text(bar.get_x() + bar.get_width() / 2.0, bar.get_height() + max_rb * 0.028,
                  f"{v:.1f} K/s", ha="center", va="bottom", fontsize=9.2, fontweight="bold")

    plt.tight_layout(rect=[0, 0.02, 1, 0.92])
    out_path = os.path.join(out_dir, "ipc_semaphore_user_vs_kernel.png")
    plt.savefig(out_path)
    plt.close(fig)
    return out_path


def plot_scaling(scaling_path: str, out_dir: str, os_label: str) -> str | None:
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
    markers = ["o", "s", "^"]
    fig, ax = plt.subplots(figsize=(9.0, 5.0), dpi=200)
    for idx, sr in enumerate(srows):
        ax.plot(
            procs_x,
            sr["vals"],
            marker=markers[idx % len(markers)],
            linewidth=2.5,
            markersize=8.0,
            color=COLORS[idx % len(COLORS)],
            label=LABELS_SHORT[idx % len(LABELS_SHORT)],
        )
    ax.set_title(f"{os_label} Multi-Process Contention Scaling (2 → 4 → 8 → 12 Procs)", fontweight="bold")
    ax.set_xlabel("Number of Competing Processes")
    ax.set_ylabel("Aggregate Throughput (Thousand ops / sec)")
    ax.set_xticks(procs_x)
    ax.set_ylim(0, max(max(sr["vals"]) for sr in srows) * 1.20)
    ax.legend(loc="best", frameon=True)
    plt.tight_layout()
    out_path = os.path.join(out_dir, "ipc_semaphore_scaling.png")
    plt.savefig(out_path)
    plt.close(fig)
    return out_path


def main() -> None:
    ap = argparse.ArgumentParser(description="Plot 3-backend NetBSD IPC Semaphore benchmarks")
    ap.add_argument("--csv", default="benchmarks/netbsd_results.csv")
    ap.add_argument("--scaling-csv", default="benchmarks/netbsd_scaling.csv")
    ap.add_argument("--out-dir", default="benchmarks")
    ap.add_argument("--os-label", default="NetBSD 11.0-amd64")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    configure_style()
    rows = load_results(args.csv)

    generated = [
        plot_overview_3panel(rows, args.out_dir, args.os_label),
        plot_cpu_and_ringbuf(rows, args.out_dir, args.os_label),
    ]
    sc = plot_scaling(args.scaling_csv, args.out_dir, args.os_label)
    if sc:
        generated.append(sc)

    print("Generated 3-backend charts:")
    for p in generated:
        print(f"  - {p}")


if __name__ == "__main__":
    main()
