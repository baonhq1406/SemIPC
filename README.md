<p align="left">
  <img src="web/logo.svg" width="44" height="44" alt="SemIPC Logo" />
</p>

# SemIPC — Semaphores in IPC (v3.0)

> **Đề tài #20:** *Implement and Demo for Semaphores in IPC*  
> **Môn học:** Lập trình Hệ thống (Systems Programming) — Linux / C11  
> **Kiến trúc tham chiếu công nghiệp:** Michael Kerrisk *TLPI* (Ch. 47), *glibc NPTL* (`sem_waitcommon.c` / BZ #12674), *musl libc*, và *PostgreSQL* (`sysv_sema.c`, `posix_sema.c`, `deadlock.c`).  
> **Quy mô:** ~10.000+ dòng mã C11/HTML/Python (16 file thực thi Linux, 0 thư viện ngoài tầng C, `-Wall -Wextra -Werror`, 20/20 tests + ASan/UBSan/LeakSanitizer).

---

## 1. Highlights & Key Capabilities

| Layer | Component | Description |
| :--- | :--- | :--- |
| **Core Semaphore Engine (`libsemipc.a`)** | **4 Interchangeable Backends** | **System V** (`semget`/`semop`/`semtimedop`/`semctl`/`SEM_UNDO` + **TLPI Ch. 47.7 `sem_otime` safe init handshake**), **POSIX Named** (`sem_open` in `/dev/shm`), **POSIX Unnamed** (`sem_init(pshared=1)` in `mmap`), and **Custom Futex Semaphore** built from scratch using dual-cache-line 64-bit atomics, **adaptive `PAUSE` spinning**, batch `futex_sem_post_n`, BZ #12674 ordering, and raw `syscall(SYS_futex)`. |
| **Reusable IPC Primitives** | `sem_primitives.c` + `sem_deadlock.c` + `ipc_trace.c` | Multi-process **2-Phase Reusable Barrier**, **Fair Turnstile RWLock**, **Zero-Copy Bounded Ring-Buffer Channel**, **Wait-For-Graph IPC Deadlock Detector** (PostgreSQL `deadlock.c` pattern), and a **Lock-Free Nanosecond Event Tracer** exporting Chrome/Perfetto JSON. |
| **10 Classic, Kernel & Pitfall Demos** | `src/demos/demo_*.c` | Race Condition, Producer-Consumer Live TUI, Fair vs Reader-Pref Readers-Writers, SysV Atomic Dining Philosophers + Deadlock + Wait-For-Zero, `SIGKILL` `SEM_UNDO`, Sleeping Barber, **Demo 9: Wait-For-Graph Deadlock Detector & Victim Rollback**, **Demo 10: TLPI & PostgreSQL Pitfalls (Init Race, 6–7× Cache-Line False Sharing, `EINTR`, Binary Over-Post)**, and 4-Workload Benchmark + `getrusage` Profiler. |
| **Flagship Production App** | `bin/sem_jobd` + `bin/sem_jobctl` | **Self-Healing Multi-Process Job Queue Cluster** combining `ipc_ringbuf_t`, `ipc_rwlock_t`, `ipc_trace_t`, and **System V `SEM_UNDO` Worker Leases**: automatically recovers interrupted jobs and respawns workers if any worker is killed with `SIGKILL (-9)`. |
| **Pure-C Web Visualizer & OS Tools** | `bin/sem_webd`, `sem_pool`, `sem_inspect`, `sem_ipc_studio` | Embedded zero-dependency **Pure-C HTTP/1.1 Server** serving an offline-ready minimalist Light/Dark + VI/EN dashboard (`web/index.html`, `web/logo.svg`) with Interactive Visual Lab (64-Bit Futex, Dining Philosophers, Wait-For-Graph), Job Cluster control + `SIGKILL` buttons, Live Demo console, Kernel IPC Inspector, and HiDPI Scaling Charts. |
| **QA, Profiling & Docs** | `tests/test_suite.c`, `scripts/`, `docs/` | **20 automated tests** (400k-op stress, batch `post_n`, TLPI `sem_otime`, WFG Deadlock Detector, False Sharing, self-healing chaos test, live HTTP API test, zero-leak audit), `make asan`, `make syscall-audit` (`strace`), 4 high-DPI matplotlib PNG charts, and complete 4-member Vietnamese report & defense docs. |

---

## 2. Quick Start

```bash
git clone https://github.com/baonhq1406/SemIPC.git
cd SemIPC

# Build library, 10 demos, Job Cluster apps, Pure-C Web Server, OS tools & test suite
make all

# Option A (Best for Live Classroom Projector): Launch Pure-C Web Visualizer
make web                 # Open http://127.0.0.1:8787 (override: make web PORT=9000)

# Option B: Launch Interactive Terminal TUI Studio
make run

# Run full 20-test automated verification, stress & self-healing suite
make test

# Run AddressSanitizer + UndefinedBehaviorSanitizer + LeakSanitizer audit
make asan

# Run full benchmark suite & generate all 4 high-DPI PNG charts in benchmarks/
make charts

# Prove 40,000 SysV semop syscalls vs 0 futex syscalls using Linux strace
make syscall-audit
```

---

## 3. Standalone Multi-Terminal Demos (Unrelated Processes — No `fork()`)

### A. Self-Healing IPC Job Cluster (`sem_jobd` + `sem_jobctl`)
```bash
# Terminal 1: Start 4-worker cluster with live TUI
./bin/sem_jobd --name prod --workers 4 --backend futex

# Terminal 2: Submit mixed compute jobs & trigger live SIGKILL self-healing!
./bin/sem_jobctl burst --name prod --count 12 --type mixed
./bin/sem_jobctl submit --name prod --type crash
./bin/sem_jobctl kill-worker --name prod --slot 0
./bin/sem_jobctl status --name prod
./bin/sem_jobctl shutdown --name prod
```

### B. Unrelated-Process Resource Pool & Kernel Inspector (`sem_pool` + `sem_inspect`)
```bash
# Terminal 1
./bin/sem_pool init --pool dbpool --slots 2 --backend posix-named
./bin/sem_pool monitor --pool dbpool

# Terminals 2–4
./bin/sem_pool worker --pool dbpool --id Worker-1 --hold 8000
./bin/sem_pool worker --pool dbpool --id Worker-2 --hold 8000
./bin/sem_pool worker --pool dbpool --id Worker-3 --try
./bin/sem_pool worker --pool dbpool --id Worker-4 --timeout 2000

# Any Terminal: inspect live Linux kernel SysV tables & /dev/shm
./bin/sem_inspect

# Cleanup
./bin/sem_pool destroy --pool dbpool --backend posix-named
```

---

## 4. Measured Performance & Profiling Results (Linux 7.0 x86_64)

| Backend | Uncontended (ns/op) | Throughput | User / Sys CPU | Ping-Pong | 4P Contended | 12P Contended | RingBuf 2P/2C |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **System V (`semop`)** | 283.7 ns | 3.52 M/s (1.0×) | 7.9 / **34.7 ms** | 3.72 µs | 352.5 K/s | 394.4 K/s | 162.0 K/s |
| **POSIX Named (`sem_open`)** | 16.1 ns | 62.30 M/s (**17.7×**) | 2.1 / **0.3 ms** | 4.09 µs | 6,313.7 K/s | 4,075.7 K/s | 1,578.9 K/s |
| **POSIX Unnamed (`sem_init`)** | 15.9 ns | 62.84 M/s (**17.8×**) | 2.3 / **0.1 ms** | 4.57 µs | 6,635.2 K/s | 4,003.0 K/s | 1,666.3 K/s |
| **Custom Futex (Adaptive Spin)** | 26.9 ns* | 37.19 M/s (**10.6×**) | 4.0 / **0.0 ms** | **0.28 µs** | 4,752.8 K/s | 3,186.3 K/s | **1,806.1 K/s** |

*\*Custom Futex captures live `fast`/`spin`/`slow`/`posts` telemetry on an isolated 2nd 64B cache line, achieving **0.28 µs** cross-process Ping-Pong (**14× faster than glibc POSIX**) and **#1 fastest Ring-Buffer IPC (`1,806 K msg/s`)**.*

- **`strace` Syscall Proof (20,000 wait+post pairs):** System V triggers **40,000 kernel `semop/semtimedop` syscalls**; POSIX Named and Custom Futex trigger **0 kernel syscalls**.
- **Generated Report Charts (`benchmarks/`):**
  - `ipc_semaphore_benchmark.png` — 3-panel Fast-Path, Ping-Pong & Contended comparison
  - `ipc_semaphore_speedup.png` — Speedup factor relative to System V
  - `ipc_semaphore_user_vs_kernel.png` — `getrusage` User vs. Kernel CPU split & Ring-Buffer IPC throughput
  - `ipc_semaphore_scaling.png` — Multi-process contention scaling (2 → 4 → 8 → 12 processes)

---

## 5. Documentation Index

- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — Layered architecture, 64-bit futex state machine, and self-healing sequence diagrams (Mermaid)
- [`docs/TEAM_WORK_SPLIT_4_MEMBERS.md`](docs/TEAM_WORK_SPLIT_4_MEMBERS.md) — Complete 4-member ownership matrix, 15-minute 4-speaker live presentation script, and Q&A split
- [`docs/REPORT_GUIDE_VN.md`](docs/REPORT_GUIDE_VN.md) — Detailed Vietnamese 30+ page Word report structure, slide deck outline, and kernel Q&A cheat-sheet
