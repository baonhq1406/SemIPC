# Kiến trúc Hệ thống SemIPC (NetBSD 11.0 / Linux · C11)

Dự án được tổ chức theo **kiến trúc 3 tầng tinh gọn (~3.300 dòng C11)** để mọi thành viên đều có thể đọc hiểu và giải thích rõ từng tập tin khi bảo vệ:

```mermaid
flowchart TB
    subgraph L3["Tầng 3: Đo đạc & Kiểm thử Tự động"]
        BENCH["demo_bench.c<br/>Fast-Path · Ping-Pong · 2→12 Procs · getrusage"]
        TEST["tests/test_suite.c<br/>10 Core Automated Tests"]
    end

    subgraph L2["Tầng 2: 6 Bài toán Đồng bộ Kinh điển (src/demos/)"]
        D1["demo_race.c<br/>Race Condition vs Mutex"]
        D2["demo_prodcons.c<br/>3-Sem RingBuf + Poison Pill"]
        D3["demo_rw.c<br/>Reader-Pref vs Fair Turnstile"]
        D4["demo_sysv_atomic.c<br/>Dining nsops=2 & Wait-For-Zero"]
        D5["demo_barber.c<br/>Sleeping Barber"]
        D6["demo_crash_undo.c<br/>SIGKILL & SEM_UNDO"]
    end

    subgraph L1["Tầng 1: Thư viện Lõi build/libsemipc.a (src/core/)"]
        UNI["ipc_sem.c<br/>Bộ hàm API dùng chung ipc_sem_t + ipc_shm_t"]
        SYSV["sysv_sem.c<br/>System V (semget/semop/semctl)"]
        POSIX["posix_sem.c<br/>POSIX Named & Unnamed (sem_open/sem_init)"]
        COM["common.c<br/>CLOCK_MONOTONIC · nanosleep · ftok"]
    end

    L3 --> UNI
    L2 --> UNI
    D4 --> SYSV
    D6 --> SYSV
    D6 --> POSIX
    UNI --> SYSV
    UNI --> POSIX
    SYSV --> COM
    POSIX --> COM
```

## Bản đồ Từng File Mã Nguồn

| File | Số dòng | Nhiệm vụ chính |
| :--- | ---: | :--- |
| `include/common.h`, `src/core/common.c` | ~143 | Đo thời gian nano/mili giây (`CLOCK_MONOTONIC`), hàm ngủ chống `EINTR`, tạo khóa `ftok()` và `xorshift32`. |
| `include/sysv_sem.h`, `src/core/sysv_sem.c` | ~330 | Tạo/mở/xóa mảng System V Semaphore, `wait`/`post`/`trywait`/`timedwait` (hỗ trợ `SEM_UNDO`), thao tác gộp nguyên tử `nsops > 1`, và `Wait-For-Zero` (`sem_op == 0`). |
| `include/posix_sem.h`, `src/core/posix_sem.c` | ~281 | Hiện thực POSIX Named (`sem_open`/`sem_unlink`) và POSIX Unnamed (`shm_open` + `mmap` + `sem_init(pshared=1)`). |
| `include/ipc_sem.h`, `src/core/ipc_sem.c` | ~366 | Bọc 3 backend sau kiểu thống nhất `ipc_sem_t` và cung cấp vùng nhớ chia sẻ `ipc_shm_t`. |
| `src/demos/demo_race.c` | ~230 | Minh họa mất cập nhật (83.3% trên NetBSD) khi thiếu khóa vs. toàn vẹn 100% (`MaxCS=1`) trên cả 3 backend. |
| `src/demos/demo_prodcons.c` | ~299 | Vòng đệm hữu hạn 3 semaphore (`empty`, `full`, `mutex`), kết thúc sạch bằng Poison Pill (`-1`), kiểm tra Sum & XOR. |
| `src/demos/demo_rw.c` | ~302 | So sánh Reader-Preference (2 sem) và Fair Turnstile (3 sem), kiểm tra checksum chống Torn Read. |
| `src/demos/demo_sysv_atomic.c` | ~235 | Dining Philosophers nguyên tử `semop(ops, 2)` vs. Deadlock tuần tự, và rào chắn `Wait-For-Zero` (`sem_op == 0`). |
| `src/demos/demo_barber.c` | ~223 | Sleeping Barber 3 semaphore (`customers`, `barbers`, `mutex`) với phòng chờ hữu hạn `K` ghế. |
| `src/demos/demo_crash_undo.c` | ~188 | Bắn `SIGKILL (-9)` vào tiến trình giữ khóa để đối chiếu POSIX (treo) vs. System V `SEM_UNDO` (tự hồi khóa). |
| `src/demos/demo_bench.c` | ~390 | Benchmark 3 backend trên 4 workload (`Fast-Path`, `Ping-Pong`, `2→12 Procs`, `RingBuf`) + `getrusage`, xuất CSV. |
| `tests/test_suite.c` | ~307 | 10 bài kiểm thử tự động xác nhận đúng mọi tính năng và cả 6 demo. |
