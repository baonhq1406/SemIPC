# SemIPC — Implement and Demo for Semaphores in IPC

> **Đề tài #20:** *Implement and Demo for Semaphores in IPC*  
> **Môn học:** Lập trình Hệ thống (Systems Programming) — **NetBSD 11.0-amd64** (tương thích đầy đủ Linux) · Thuần **C11**  
> **Quy mô tinh gọn:** ~3.300 dòng C11 thuần (16 tập tin mã nguồn, 0 thư viện C ngoài, `-Wall -Wextra -Werror`, **10/10 tests PASS** & `0` rò rỉ trong `ipcs -s`).

---

## 1. Cấu trúc Dự án (3 Tầng — 100% Đúng trọng tâm)

```text
sem_ipc_project/
├── Makefile                    # Chuẩn POSIX: chạy đồng nhất trên NetBSD bmake & Linux gmake
├── include/
│   ├── common.h                # Thời gian (CLOCK_MONOTONIC), sleep chống EINTR, tạo khóa ftok
│   ├── sysv_sem.h              # System V Semaphore (semget/semop/semctl, atomic batch, Wait-For-Zero, SEM_UNDO)
│   ├── posix_sem.h             # POSIX Named (sem_open) & POSIX Unnamed (sem_init pshared=1 + mmap)
│   └── ipc_sem.h               # Bộ hàm API dùng chung ipc_sem_t cho 3 backend + tiện ích Shared Memory ipc_shm_t
├── src/
│   ├── core/                   # 4 file lõi (~920 dòng) đóng gói thành build/libsemipc.a
│   │   ├── common.c
│   │   ├── sysv_sem.c
│   │   ├── posix_sem.c
│   │   └── ipc_sem.c
│   └── demos/                  # 6 bài demo kinh điển + 1 benchmark (~1.870 dòng)
│       ├── demo_race.c         # Demo 1: Race Condition (không khóa) vs. Mutual Exclusion (3 backend)
│       ├── demo_prodcons.c     # Demo 2: Producer–Consumer (empty, full, mutex + Poison Pill + Sum/XOR)
│       ├── demo_rw.c           # Demo 3: Readers–Writers (Reader-Preference vs. Fair Turnstile)
│       ├── demo_sysv_atomic.c  # Demo 4: Dining Philosophers (Atomic nsops=2 vs. Deadlock) & Wait-For-Zero
│       ├── demo_barber.c       # Demo 5: Sleeping Barber (customers, barbers, mutex + ghế chờ hữu hạn)
│       ├── demo_crash_undo.c   # Demo 6: Cứu hộ SIGKILL (-9) — POSIX kẹt vĩnh viễn vs. System V SEM_UNDO
│       └── demo_bench.c        # Demo 7: Benchmark so sánh 3 backend (Fast-Path, Ping-Pong, 2→12 Procs, getrusage)
├── tests/test_suite.c          # 10 bài kiểm thử tự động cho cả 3 backend & 6 bài demo
├── scripts/plot_benchmarks.py  # Vẽ 3 biểu đồ so sánh hiệu năng từ CSV thực đo
├── benchmarks/                 # Dữ liệu CSV & 3 biểu đồ PNG thực đo trên NetBSD 11.0-amd64
├── docs/                       # Hướng dẫn NetBSD, Kiến trúc & Bộ câu hỏi Q&A bảo vệ
└── slides/                     # 15 slide báo cáo chuẩn khung VKU (HTML, PDF, PPTX)
```

---

## 2. Hướng dẫn Biên dịch & Chạy Trực tiếp trên NetBSD 11.0 (và Linux)

```sh
# 1. Biên dịch thư viện lõi, 7 chương trình demo và bộ kiểm thử (0 cảnh báo)
make clean && make all

# 2. Chạy toàn bộ 10 bài kiểm thử tự động & xác nhận không rò rỉ bảng SysV
make test
ipcs -s

# 3. Chạy từng bài Demo trực quan trên Terminal
make demo-race       # Demo 1: Mất 83.3% cập nhật khi không khóa vs. 0% khi có Semaphore
make demo-prodcons   # Demo 2: Producer-Consumer + Poison Pill + kiểm tra Sum/XOR
make demo-rw         # Demo 3: So sánh Reader-Preference vs. Fair Turnstile
make demo-dining     # Demo 4: Dining Philosophers (Atomic nsops=2 vs. Deadlock) & Wait-For-Zero
make demo-barber     # Demo 5: Sleeping Barber đa tiến trình
make demo-crash      # Demo 6: Bắn SIGKILL (-9) chứng minh System V SEM_UNDO tự hồi khóa

# 4. Chạy Benchmark so sánh 3 cơ chế Semaphore & vẽ biểu đồ PNG
make bench
make charts          # (Chạy trên máy có python3 + matplotlib)
```

Mọi bài demo hỗ trợ đổi backend linh hoạt qua cờ `--backend sysv | posix-named | posix-unnamed`, ví dụ:
```sh
./bin/demo_prodcons --backend sysv --verbose --items 6
./bin/demo_rw --backend posix-unnamed --mode both
./bin/demo_sysv_atomic --mode barrier
```

---

## 3. Kết quả Thực nghiệm trên NetBSD 11.0-amd64 (`GENERIC`, `gcc 12.5.0`)

Đo trực tiếp bằng `make bench` (`./bin/demo_bench --fast`) trên máy ảo VirtualBox NetBSD 11.0 (1 vCPU):

| Backend | Fast-Path (ns/op) | Thông lượng | So với SysV | Kernel CPU (`getrusage`) | Ping-Pong | 4P Contended | 12P Contended | RingBuf 2P/2C |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **System V (`semget/semop`)** | 468.7 ns | 2.13 M/s | 1.00× | 14.1 ms | 10.10 µs | 2,210 K/s | 2,193 K/s | 76.7 K/s |
| **POSIX Named (`sem_open`)** | 170.5 ns | 5.86 M/s | **2.75×** | 5.1 ms | **9.22 µs** | **5,741 K/s** | 5,785 K/s | 84.4 K/s |
| **POSIX Unnamed (`sem_init(1)`)** | **164.5 ns** | **6.08 M/s** | **2.85×** | **4.9 ms** | 9.33 µs | 5,713 K/s | **6,170 K/s** | **84.5 K/s** |

- **Nhận xét chính trên NetBSD 11.0:**
  1. **POSIX Named & POSIX Unnamed nhanh hơn System V ~2.7–2.85×** (cả trên Fast-Path lẫn tranh chấp 2–12 tiến trình) vì nhân `_ksem` của NetBSD nhẹ hơn `semop()` (vốn phải kiểm tra mảng `sembuf`, quyền SysV và bảng `SEM_UNDO`).
  2. **System V giữ 3 tính năng độc quyền** mà POSIX không có: thao tác gộp nguyên tử `semop(nsops > 1)` (phá Deadlock Dining Philosophers), `Wait-For-Zero` (`sem_op == 0`), và tự động hoàn tác khóa sau `SIGKILL` (`SEM_UNDO` qua hàm nhân `semexit()`).

---

## 4. Tài liệu & Slide Báo cáo

- [`docs/NETBSD_GUIDE.md`](docs/NETBSD_GUIDE.md) — Hướng dẫn biên dịch, chạy demo và quản lý IPC (`ipcs -s`, `ipcrm`, `/var/shm`, `SEMMNI`) trên NetBSD 10/11
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — Kiến trúc 3 tầng & giải thích ngắn gọn từng file mã nguồn
- [`docs/DEFENSE_QA_GUIDE.md`](docs/DEFENSE_QA_GUIDE.md) — Tài liệu ôn bảo vệ & bộ câu hỏi phản biện chi tiết cho nhóm 4 người
- [`slides/index.html`](slides/index.html) / [`slides/SemIPC_Presentation_VKU.pdf`](slides/SemIPC_Presentation_VKU.pdf) / [`slides/SemIPC_Presentation_VKU.pptx`](slides/SemIPC_Presentation_VKU.pptx) — 15 slide báo cáo chuẩn khung VKU
