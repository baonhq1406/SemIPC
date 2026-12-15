#!/usr/bin/env python3
"""
Generate 4 publication-grade high-DPI benchmark & kernel profiling PNG charts
for the 4-member Systems Programming Final Project report and slides:
  1. ipc_semaphore_benchmark.png      (3-panel overview: Fast-Path, Ping-Pong, Contended)
  2. ipc_semaphore_speedup.png        (Speedup relative to System V)
  3. ipc_semaphore_scaling.png        (Multi-process contention scaling: 2 -> 4 -> 8 -> 12 procs)
  4. ipc_semaphore_user_vs_kernel.png (User CPU vs Kernel CPU time + RingBuf IPC throughput)
"""

import csv
import os
import sys

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt


def main():
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <results.csv> <output_dir> [scaling.csv]")
        sys.exit(1)

    csv_path = sys.argv[1]
    out_dir = sys.argv[2]
    scaling_path = sys.argv[3] if len(sys.argv) > 3 else os.path.join(out_dir, "scaling.csv")
    os.makedirs(out_dir, exist_ok=True)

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

    labels = [
        "System V\n(semop)",
        "POSIX\nNamed\n(sem_open)",
        "POSIX\nUnnamed\n(sem_init)",
        "Custom\nFutex\n(SYS_futex)",
    ][:len(rows)]
    short_labels = ["System V", "POSIX Named", "POSIX Unnamed", "Custom Futex"][:len(rows)]
    colors = ["#E76F51", "#2A9D8F", "#264653", "#3B82F6"][:len(rows)]

    plt.rcParams.update({
        "font.size": 9.5,
        "axes.titlesize": 11.5,
        "axes.titleweight": "bold",
        "axes.grid": True,
        "grid.alpha": 0.28,
        "axes.spines.top": False,
        "axes.spines.right": False,
    })

    generated = []

    # Chart 1: 3-panel comprehensive dashboard
    fig, axes = plt.subplots(1, 3, figsize=(16.0, 5.4), dpi=200)
    fig.suptitle(
        "Linux IPC Semaphore Performance Benchmark: System V vs. POSIX vs. Custom Futex",
        fontsize=14, fontweight="bold", y=0.98
    )

    vals1 = [r["uncont_mops"] for r in rows]
    bars1 = axes[0].bar(labels, vals1, color=colors, width=0.58, edgecolor="#222", linewidth=0.7)
    axes[0].set_title("Uncontended Fast-Path\n(Higher is Better)")
    axes[0].set_ylabel("Throughput (Million ops / sec)")
    axes[0].set_ylim(0, max(vals1) * 1.24)
    for bar, r in zip(bars1, rows):
        axes[0].text(bar.get_x() + bar.get_width() / 2.0, bar.get_height() + max(vals1) * 0.025,
                     f"{r['uncont_mops']:.1f} M/s\n({r['uncont_ns']:.0f} ns)",
                     ha="center", va="bottom", fontsize=8.8, fontweight="bold")

    vals2 = [r["pingpong_us"] for r in rows]
    bars2 = axes[1].bar(labels, vals2, color=colors, width=0.58, edgecolor="#222", linewidth=0.7)
    axes[1].set_title("Cross-Process Ping-Pong Latency\n(Lower is Better)")
    axes[1].set_ylabel("Round-Trip Wakeup Latency (µs)")
    axes[1].set_ylim(0, max(vals2) * 1.24)
    for bar, v in zip(bars2, vals2):
        axes[1].text(bar.get_x() + bar.get_width() / 2.0, bar.get_height() + max(vals2) * 0.025,
                     f"{v:.2f} µs", ha="center", va="bottom", fontsize=9, fontweight="bold")

    vals3 = [r["contended_kops"] for r in rows]
    bars3 = axes[2].bar(labels, vals3, color=colors, width=0.58, edgecolor="#222", linewidth=0.7)
    axes[2].set_title("4-Process Contended Mutex\n(Higher is Better)")
    axes[2].set_ylabel("Throughput (Thousand ops / sec)")
    axes[2].set_ylim(0, max(vals3) * 1.24)
    for bar, v in zip(bars3, vals3):
        axes[2].text(bar.get_x() + bar.get_width() / 2.0, bar.get_height() + max(vals3) * 0.025,
                     f"{v:.0f} K/s", ha="center", va="bottom", fontsize=9, fontweight="bold")

    plt.tight_layout(rect=[0, 0.02, 1, 0.92])
    out1 = os.path.join(out_dir, "ipc_semaphore_benchmark.png")
    plt.savefig(out1)
    plt.close(fig)
    generated.append(out1)

    # Chart 2: Speedup relative to System V
    sysv_ns = rows[0]["uncont_ns"]
    speedups = [sysv_ns / r["uncont_ns"] for r in rows]
    fig2, ax = plt.subplots(figsize=(8.6, 4.7), dpi=200)
    bars = ax.barh(short_labels[::-1], speedups[::-1], color=colors[::-1], height=0.55, edgecolor="#222", linewidth=0.7)
    ax.set_title("Uncontended Fast-Path Speedup Relative to System V Semaphore", fontweight="bold")
    ax.set_xlabel("Speedup Factor (× faster than System V semop)")
    ax.set_xlim(0, max(speedups) * 1.22)
    for bar, sp in zip(bars, speedups[::-1]):
        ax.text(bar.get_width() + max(speedups) * 0.02, bar.get_y() + bar.get_height() / 2.0,
                f"{sp:.1f}×", va="center", ha="left", fontsize=10, fontweight="bold")
    plt.tight_layout()
    out2 = os.path.join(out_dir, "ipc_semaphore_speedup.png")
    plt.savefig(out2)
    plt.close(fig2)
    generated.append(out2)

    # Chart 3: User vs Kernel CPU Time + Ring-Buffer IPC Throughput
    fig3, (ax_l, ax_r) = plt.subplots(1, 2, figsize=(13.5, 5.0), dpi=200)
    fig3.suptitle("Kernel Overhead Profiling (getrusage) & End-to-End Ring-Buffer IPC Throughput",
                  fontsize=13, fontweight="bold", y=0.98)

    u_ms = [r["user_ms"] for r in rows]
    s_ms = [r["sys_ms"] for r in rows]
    ax_l.bar(labels, u_ms, label="User-Space CPU (ms)", color="#2A9D8F", width=0.55, edgecolor="#222", linewidth=0.6)
    ax_l.bar(labels, s_ms, bottom=u_ms, label="Kernel-Space CPU (ms)", color="#E76F51", width=0.55, edgecolor="#222", linewidth=0.6)
    ax_l.set_title("CPU Time Split During Uncontended Loop\n(Lower Kernel Time = Zero-Syscall Fast Path)")
    ax_l.set_ylabel("CPU Time (ms)")
    ax_l.legend(loc="upper right")
    tot_cpu = [u + s for u, s in zip(u_ms, s_ms)]
    ax_l.set_ylim(0, max(tot_cpu) * 1.25 if max(tot_cpu) > 0 else 10)
    for idx, (u, s) in enumerate(zip(u_ms, s_ms)):
        ax_l.text(idx, u + s + max(tot_cpu) * 0.025, f"sys: {s:.1f}ms",
                  ha="center", va="bottom", fontsize=8.5, fontweight="bold")

    rb_vals = [r["ringbuf_kmsg"] for r in rows]
    bars_rb = ax_r.bar(labels, rb_vals, color=colors, width=0.55, edgecolor="#222", linewidth=0.7)
    ax_r.set_title("2-Producer / 2-Consumer Shared-Memory Ring Buffer\n(Higher is Better)")
    ax_r.set_ylabel("Message Throughput (Thousand msg / sec)")
    ax_r.set_ylim(0, max(rb_vals) * 1.24 if max(rb_vals) > 0 else 10)
    for bar, v in zip(bars_rb, rb_vals):
        ax_r.text(bar.get_x() + bar.get_width() / 2.0, bar.get_height() + max(rb_vals) * 0.025,
                  f"{v:.0f} K/s", ha="center", va="bottom", fontsize=9, fontweight="bold")

    plt.tight_layout(rect=[0, 0.02, 1, 0.92])
    out3 = os.path.join(out_dir, "ipc_semaphore_user_vs_kernel.png")
    plt.savefig(out3)
    plt.close(fig3)
    generated.append(out3)

    # Chart 4: Multi-Process Contention Scaling Line Chart
    if os.path.exists(scaling_path):
        srows = []
        with open(scaling_path, newline="", encoding="utf-8") as f:
            for r in csv.DictReader(f):
                srows.append({
                    "backend": r["backend"],
                    "vals": [float(r["p2_kops"]), float(r["p4_kops"]), float(r["p8_kops"]), float(r["p12_kops"])]
                })
        procs_x = [2, 4, 8, 12]
        markers = ["o", "s", "^", "D"]
        fig4, ax4 = plt.subplots(figsize=(9.2, 5.0), dpi=200)
        for idx, sr in enumerate(srows):
            ax4.plot(procs_x, sr["vals"], marker=markers[idx % 4], linewidth=2.4, markersize=7.5,
                     color=colors[idx % len(colors)], label=short_labels[idx % len(short_labels)])
        ax4.set_title("Multi-Process Contention Scaling (2 → 4 → 8 → 12 Concurrent Processes)", fontweight="bold")
        ax4.set_xlabel("Number of Competing Processes")
        ax4.set_ylabel("Aggregate Throughput (Thousand ops / sec)")
        ax4.set_xticks(procs_x)
        ax4.legend(loc="best", frameon=True)
        plt.tight_layout()
        out4 = os.path.join(out_dir, "ipc_semaphore_scaling.png")
        plt.savefig(out4)
        plt.close(fig4)
        generated.append(out4)

    print("Generated charts:")
    for g in generated:
        print(f"  - {g}")


if __name__ == "__main__":
    main()
