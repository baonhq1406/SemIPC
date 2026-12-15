# Tài Liệu Hướng Dẫn Báo Cáo, Slide & Kịch Bản Bảo Vệ Đồ Án
## Đề tài #20: Implement and Demo for Semaphores in IPC (Lập trình Hệ thống)

> Tài liệu này cung cấp đầy đủ khung báo cáo chuẩn 30+ trang (chiếm **30% điểm**), dàn ý slide thuyết trình (**30% điểm**), kịch bản demo trực tiếp (**40% điểm**), và bộ câu hỏi phản biện chuyên sâu giúp nhóm đạt điểm tối đa.

---

## PHẦN A — CẤU TRÚC BÁO CÁO WORD (TỐI THIỂU 30 TRANG)

### Chương 1: Tổng quan về Giao tiếp Liên tiến trình (IPC) và Đồng bộ hóa (~5 trang)
1. **Đặt vấn đề (1.5 trang):**
   - Không gian địa chỉ ảo tách biệt giữa các tiến trình trên Linux (`fork()`, virtual memory isolation).
   - Nhu cầu chia sẻ dữ liệu tốc độ cao qua Shared Memory (`shmget` / `shm_open` + `mmap`) và vấn đề **Race Condition (Điều kiện tranh chấp)** khi nhiều tiến trình cùng truy cập vùng găng (Critical Section).
   - Yêu cầu bài toán đồng bộ: Mutual Exclusion (Loại trừ tương hỗ), Progress (Tiến triển), Bounded Waiting (Chờ hữu hạn).
2. **Phân loại các cơ chế IPC trên UNIX/Linux (2 trang):**
   - Data Transfer IPC: Pipe, FIFO, Message Queue, Shared Memory, UNIX/INET Socket.
   - Synchronization IPC: Signal, File Lock (`flock`/`fcntl`), **Semaphore**.
   - Bảng so sánh theo tiêu chí môn học (đồng bộ/bất đồng bộ, tiến trình có quan hệ/độc lập, phạm vi máy cục bộ/mạng, dữ liệu biến đổi).
3. **Mục tiêu và phạm vi đồ án (1.5 trang):**
   - Thiết kế thư viện `libsemipc` hỗ trợ đồng thời **4 kiến trúc Semaphore**: System V, POSIX Named, POSIX Unnamed (`pshared=1`), và **Custom Futex Semaphore tự hiện thực từ đầu**, kèm **3 thư viện primitive tái sử dụng** (`ipc_barrier_t`, `ipc_rwlock_t`, `ipc_ringbuf_t`) và bộ ghi dấu vết sự kiện nano-giây (`ipc_trace_t`, xuất Chrome/Perfetto JSON).
   - Xây dựng **10 kịch bản Demo** (đủ cả 4 bài toán kinh điển hệ điều hành, cơ chế nhân, bộ phát hiện Deadlock Wait-For-Graph, và các bẫy TLPI/PostgreSQL False Sharing), **ứng dụng thực tế Self-Healing Job Cluster (`sem_jobd` + `sem_jobctl`)**, **máy chủ Web Visualizer thuần C (`sem_webd` + `web/index.html` + `web/logo.svg`)**, công cụ kiểm tra Kernel `sem_inspect`, bộ **20 bài kiểm thử tự động** (`make test` & `make asan`) và bộ Benchmark/Profiling hiệu năng 4 biểu đồ.
   - Bảng phân công nhiệm vụ chi tiết cho **4 thành viên** (xem thêm `docs/TEAM_WORK_SPLIT_4_MEMBERS.md` và `docs/ARCHITECTURE.md`).

### Chương 2: Cơ sở lý thuyết và Kiến trúc Nhân Linux của Semaphore (~9 trang)
1. **Khái niệm Dijkstra Semaphore (1.5 trang):**
   - Định nghĩa toán học: biến nguyên không âm `S` với 2 phép toán nguyên tử `P(S)` (`wait`/`down`) và `V(S)` (`signal`/`post`/`up`).
   - Phân biệt **Binary Semaphore** (`S ∈ {0, 1}` — dùng cho Mutual Exclusion) và **Counting Semaphore** (`S ∈ [0, N]` — quản lý pool tài nguyên hữu hạn).
   - Phân biệt Semaphore vs Mutex (khái niệm ownership: Semaphore có thể `wait` ở tiến trình A và `post` ở tiến trình B — dùng cho signaling/Producer-Consumer).
2. **System V Semaphores (`<sys/sem.h>`) (2.5 trang):**
   - Khóa IPC `key_t` qua `ftok(pathname, proj_id)` và `IPC_PRIVATE`.
   - Cấu trúc trong nhân Linux: `struct semid_ds`, `struct ipc_perm`, mảng các `struct sem` (`semval`, `sempid`, `semncnt`, `semzcnt`).
   - Bộ 3 system calls cốt lõi: `semget(2)`, `semop(2)` / `semtimedop(2)`, `semctl(2)` (`SETVAL`, `SETALL`, `GETVAL`, `IPC_STAT`, `IPC_RMID`, `SEM_INFO`, `SEM_STAT`).
   - **Điểm mạnh độc quyền của System V:**
     - **Semaphore Set & Atomic Multi-Op**: thực thi đồng thời mảng `struct sembuf[]` theo nguyên lý *All-or-Nothing*.
     - **Wait-For-Zero (`sem_op == 0`)**: chặn tiến trình cho tới khi giá trị semaphore giảm về đúng 0.
     - **Cơ chế `SEM_UNDO`**: danh sách `sem_undo` (`semadj`) theo từng tiến trình trong nhân (`exit_sem()`), tự động hoàn tác khi tiến trình crash đột ngột bằng `SIGKILL`.
   - Nhược điểm kinh điển: *Initialization Race* giữa `semget` và `semctl(SETVAL)`, mọi lệnh `semop` đều phải chuyển ngữ cảnh vào Kernel Mode.
3. **POSIX Semaphores (`<semaphore.h>`) (2.5 trang):**
   - **POSIX Named Semaphores**: `sem_open`, `sem_wait`, `sem_trywait`, `sem_timedwait`, `sem_post`, `sem_getvalue`, `sem_close`, `sem_unlink`. Lưu trữ tại `/dev/shm/sem.<name>` (tmpfs trên Linux). Khởi tạo nguyên tử trong 1 lời gọi `sem_open(..., O_CREAT, mode, value)`.
   - **POSIX Unnamed Process-Shared Semaphores**: `sem_init(&sem, pshared=1, value)` đặt trong vùng nhớ chia sẻ (`shm_open` + `mmap(MAP_SHARED)`), `sem_destroy`.
   - So sánh chi tiết System V vs POSIX (Bảng 8 tiêu chí: phạm vi, cấu trúc, hiệu năng, bước nhảy, khởi tạo, `SEM_UNDO`, công cụ kiểm tra `ipcs -s` vs `/dev/shm`).
4. **Cơ chế Linux `futex(2)` và Thiết kế Semaphore tự hiện thực (2.5 trang):**
   - Tại sao POSIX Semaphore trên Linux nhanh hơn System V ~20 lần? -> **Fast Userspace Mutex (`futex`)**.
   - **Fast Path (Không tranh chấp):** dùng chỉ thị nguyên tử CPU (`LOCK CMPXCHG` qua C11 `<stdatomic.h>`) hoàn toàn ở User Space -> **0 system calls**.
   - **Slow Path (Có tranh chấp):** gọi `syscall(SYS_futex, uaddr, FUTEX_WAIT, 0, ...)` để đưa tiến trình vào hàng đợi ngủ trong nhân, và `FUTEX_WAKE` khi có tiến trình đang chờ.
   - **Bài toán Lost Wakeup & Giải pháp gộp 64-bit Atomic:** Giải thích vì sao tách 2 biến `count` và `waiters` riêng dễ gây race condition, và cách dự án gộp `[waiters:32 | value:32]` vào một biến `atomic_uint_fast64_t` duy nhất (tương tự thiết kế `glibc NPTL`), kết hợp `FUTEX_WAIT` (non-private, băm theo physical page/inode để hoạt động đa tiến trình IPC!).

### Chương 3: Thiết kế Hệ thống và Hiện thực Mã nguồn (~9 trang)
1. **Kiến trúc tổng thể (Sơ đồ khối):**
   - Lớp Core Library (`libsemipc.a`): `common`, `sysv_sem`, `posix_sem`, `futex_sem`, lớp đa hình `ipc_sem`, và công cụ vẽ giao diện `tui`.
   - Lớp Ứng dụng & Demo: 6 chương trình Demo, 2 công cụ hệ thống (`sem_pool`, `sem_inspect`), 1 Launcher `sem_ipc_studio`, 1 bộ kiểm thử `test_suite`.
2. **Chi tiết hiện thực từng thành phần (kèm đoạn mã trọng tâm & lưu đồ):**
   - Thiết kế `futex_sem_t` 64-byte cache-line aligned, thuật toán `futex_sem_wait`, `futex_sem_timedwait_ms` (dùng `FUTEX_WAIT_BITSET` + `CLOCK_MONOTONIC` tránh trôi thời gian), `futex_sem_post` chống tràn `EOVERFLOW`.
   - Chuẩn hóa mã lỗi `EAGAIN -> ETIMEDOUT` cho `semtimedop(2)` trong `sysv_sem.c`.
   - Xử lý tín hiệu `SIGINT`/`SIGTERM` (tắt `SA_RESTART`) giúp mọi demo dọn sạch tài nguyên IPC không gây rò rỉ (`0 leaks`).
   - Kỹ thuật chống nhấp nháy giao diện Terminal (Single-Write Frame Buffer trong `tui.c` + căn lề UTF-8).
3. **Thiết kế 7 Kịch bản Demo & Công cụ:**
   - **Demo 1 (`demo_race`):** So sánh đếm không khóa vs 4 backend Semaphore.
   - **Demo 2 (`demo_prodcons`):** Ring buffer đa Producer / đa Consumer với 3 semaphore (`empty`, `full`, `mutex`), mô hình **Poison Pill** để đóng Consumer sạch sẽ, và kiểm chứng toàn vẹn dữ liệu (Sum + XOR + Checksum từng gói tin).
   - **Demo 3 (`demo_rw`):** Readers-Writers đa tiến trình kiểm tra **Torn Read** bằng checksum đa từ; so sánh chính sách **Reader-Preference (2 sem)** vs **Fair Turnstile (3 sem)** chống đói tài nguyên Writer (Writer Starvation).
   - **Demo 4 (`demo_sysv_atomic`):** Dining Philosophers với giao dịch nguyên tử 2 đũa trong 1 lệnh `semop(nsops=2)` (so sánh trực tiếp với chế độ `--mode deadlock` bị phát hiện bởi `semtimedop`) + Hàng rào đồng bộ `Wait-For-Zero (sem_op == 0)`.
   - **Demo 5 (`demo_crash_undo`):** Thí nghiệm bắn `SIGKILL (-9)` tiến trình đang giữ khóa — chứng minh POSIX & SysV không có `SEM_UNDO` bị deadlock vĩnh viễn, trong khi `SysV + SEM_UNDO` tự phục hồi trong < 1 ms.
   - **Demo 6 (`sem_pool` + `sem_inspect`):** Ứng dụng quản lý Resource Pool giữa các tiến trình **hoàn toàn độc lập** (không `fork()`), hỗ trợ blocking, `--try` (`EAGAIN`), `--timeout` (`ETIMEDOUT`), cùng công cụ `sem_inspect` đọc trực tiếp bảng nhân `SEM_INFO`/`SEM_STAT` và `/dev/shm`.
   - **Demo 8 (`demo_barber`):** Bài toán **Sleeping Barber** đa tiến trình (3 semaphore `customers`, `barbers`, `mutex`), hoàn thiện trọn bộ 4 bài toán đồng bộ kinh điển hệ điều hành, xuất file Chrome Trace JSON.
   - **Ứng dụng chủ lực (`sem_jobd` + `sem_jobctl`):** Cụm xử lý tác vụ đa tiến trình tự phục hồi (*Self-Healing Job Queue Cluster*) kết hợp `ipc_ringbuf_t`, `ipc_rwlock_t`, `ipc_trace_t` và System V `SEM_UNDO` Worker Lease — khi worker bị `SIGKILL (-9)` giữa chừng, nhân Linux tự trả khóa, Master phát hiện qua `waitpid(WNOHANG)`, đẩy lại job vào hàng đợi (`attempt=2`) và tự `fork()` worker thay thế.
   - **Máy chủ Web Visualizer thuần C (`sem_webd` + `web/index.html` + `web/logo.svg`):** HTTP/1.1 Server viết hoàn toàn bằng C11 + POSIX Socket (`AF_INET`, 0 thư viện ngoài), cung cấp giao diện 6 màn hình tối giản hoạt động hoàn toàn offline gồm Overview, Visual Lab (64-Bit Futex, Dining Philosophers, Wait-For-Graph), Job Cluster + nút bắn `SIGKILL`, trình chạy 10 C Demos, Kernel Inspector thời gian thực và biểu đồ Benchmark tương tác.

### Chương 4: Thực nghiệm, Kiểm thử và Đánh giá Hiệu năng (~6 trang)
1. **Môi trường thực nghiệm:** Ubuntu Linux (Kernel 7.0 x86_64), Intel Core i5-12500H (16 logical CPUs), GCC 15.2 (`-std=c11 -O2 -Wall -Wextra -Werror`).
2. **Kết quả kiểm thử tự động (`make test` — 20/20 PASS) và Kiểm toán bộ nhớ (`make asan`):**
   - Toàn bộ **20/20 test suite** đạt 100%: 4 backend cơ bản, `ETIMEDOUT`/wakeup, counting semaphore bound, stress test **400.000 ops** trên Custom Futex, SysV atomic batch, Wait-For-Zero, `SEM_UNDO` + `SIGKILL`, 2-phase Reusable Barrier (4 backend × 6 procs × 25 phases), Fair RWLock, RingBuffer 1.000 gói tin, Event Tracer + Perfetto JSON, Sleeping Barber, **Self-Healing Job Cluster (`SIGKILL` recovery)**, **HTTP API `sem_webd`**, toàn bộ demo binaries, Custom Futex Batch Wakeup (`post_n`), TLPI `sem_otime` handshake, Wait-For-Graph Deadlock Detector, Pitfalls (False Sharing + `EINTR`), và **0 rò rỉ IPC** trên cả `/dev/shm` lẫn nhân System V `SEM_INFO`.
   - Kiểm toán AddressSanitizer + UndefinedBehaviorSanitizer + LeakSanitizer (`make asan`): **20/20 PASS**, 0 lỗi bộ nhớ, 0 UB, 0 memory leak.
3. **Phân tích kết quả Benchmark (`make charts`) & Kiểm chứng Syscall (`make syscall-audit`) — Chèn 4 biểu đồ PNG từ `benchmarks/`:**
   - Chèn đầy đủ 4 hình: `ipc_semaphore_benchmark.png`, `ipc_semaphore_speedup.png`, `ipc_semaphore_user_vs_kernel.png`, và `ipc_semaphore_scaling.png`.
   - **Phân tích chuyên sâu:**
     - *Uncontended Fast-Path:* POSIX Unnamed (`~15.9 ns/op`), POSIX Named (`~16.1 ns/op`), và Custom Futex (`~26.9 ns/op`) bỏ xa System V (`~283.7 ns/op`).
     - *Bằng chứng `getrusage` & `strace`:* System V tiêu tốn **`~34.7 ms` Kernel CPU** và phát sinh đúng **40.000 lời gọi hệ thống `semtimedop`** cho 20.000 cặp wait+post; trong khi POSIX Named và Custom Futex tốn **`0.0 ms` Kernel CPU** và **0 lời gọi `futex`**!
     - *Ping-Pong Latency (2 tiến trình đánh thức luân phiên):* Custom Futex đạt **`~0.26–0.28 µs/RT`** — nhanh hơn **~14×** so với glibc POSIX (`~4.0–4.6 µs/RT`) nhờ cơ chế **Adaptive Spin (`64×PAUSE`)**.
     - *Contention Scaling (2 → 4 → 8 → 12 tiến trình) & Ring-Buffer 2P/2C:* Nhóm Futex vượt trội System V và Custom Futex đạt hạng #1 trên Ring-Buffer IPC (`~1,300–1,806 K msg/s`, gấp **8–11×** System V `~162 K msg/s`).

### Chương 5: Kết luận và Hướng phát triển (~2 trang)
- Tổng kết các kết quả đạt được (đáp ứng trọn vẹn cả 2 vế **Implement** và **Demo**).
- Bài học kinh nghiệm: khi nào chọn POSIX Semaphore (hiệu năng cao, API sạch, hiện đại) vs khi nào chọn System V Semaphore (cần `SEM_UNDO` chống crash hoặc giao dịch nguyên tử nhiều semaphore / `wait-for-zero`).
- Hướng mở rộng: Priority Inheritance (`FUTEX_LOCK_PI`), giám sát qua eBPF/perf, tích hợp giao diện Web Visualizer qua WebSocket.

---

## PHẦN B — DÀN Ý SLIDE THUYẾT TRÌNH (12–15 SLIDES — 30% ĐIỂM)

1. **Slide 1:** Tiêu đề đề tài, tên môn học, danh sách thành viên & phân công.
2. **Slide 2:** Đặt vấn đề — Shared Memory nhanh nhưng xảy ra Race Condition như thế nào?
3. **Slide 3:** Bản đồ IPC trên Linux & vai trò đồng bộ của Semaphore (Binary vs Counting).
4. **Slide 4:** Kiến trúc System V Semaphores (`ftok`, `semget`, `semop`, `semctl`, `SEM_UNDO`, Semaphore Sets).
5. **Slide 5:** Kiến trúc POSIX Semaphores (Named `/dev/shm` vs Unnamed `pshared=1`).
6. **Slide 6:** Điểm nhấn kỹ thuật — **Tự hiện thực IPC Semaphore bằng C11 Atomics + Linux `futex(2)`** (sơ đồ 64-bit state `[waiters|value]` và Fast Path vs Slow Path).
7. **Slide 7:** Kiến trúc tổng thể hệ thống `libsemipc` (4 backends đa hình + 7 demos + 2 tools).
8. **Slide 8:** Demo 1 & 2 — Race Condition & Producer-Consumer Ring Buffer (chụp màn hình Live TUI).
9. **Slide 9:** Demo 3 — Readers-Writers Shared DB (Fair Turnstile chống Writer Starvation).
10. **Slide 10:** Demo 4 & 5 — Sức mạnh độc quyền của System V: Atomic Dining Philosophers, Wait-For-Zero & `SEM_UNDO` cứu hộ khi `SIGKILL (-9)`.
11. **Slide 11:** Demo 6 — Unrelated Processes Resource Pool & Kernel Inspector (`sem_inspect`).
12. **Slide 12:** Kết quả Benchmark (chèn 2 biểu đồ PNG từ `benchmarks/`) & phân tích tại sao nhanh hơn 18–22×.
13. **Slide 13:** Kiểm thử chất lượng (20/20 Test Suite, 400k stress test, ASan/UBSan, 0 IPC leaks).
14. **Slide 14:** So sánh tổng hợp & Khuyến nghị chọn Semaphore trong thực tế — Q&A.

---

## PHẦN C — KỊCH BẢN DEMO TRỰC TIẾP TRƯỚC GIẢNG VIÊN (8–10 PHÚT — 40% ĐIỂM)

Chạy sẵn từ thư mục `sem_ipc_project/`:

1. **Phút 0–1 (Chứng minh build sạch & test pass):**
   - Chạy `make clean && make all && make test` -> cho thấy biên dịch sạch `-Werror`, 20/20 test pass (kể cả 400,000-op stress test trên Custom Futex).
2. **Phút 1–3 (Khởi chạy Interactive Studio `./bin/sem_ipc_studio`):**
   - Chọn **[1] Demo 1 (Race Condition):** Chỉ rõ Phase A mất hàng nghìn lượt cập nhật (`MaxCS=8`), trong khi cả 4 backend đều đạt chính xác 100% và cho thấy Custom Futex đạt ~77% fast-path (0 syscall).
   - Chọn **[b]** chuyển sang `futex`, rồi chọn **[2] Demo 2 (Producer-Consumer Live TUI):** Cho giảng viên xem thanh `EMPTY`/`FULL`, trạng thái `WAIT_EMPTY`/`IN_CS`, và kết quả `Sum MATCH / XOR MATCH / 0 errors`.
3. **Phút 3–5 (System V Exclusive Power):**
   - Chọn **[5] Deadlock Mode:** Cho thấy 5 triết gia bị deadlock thực sự và bị `semtimedop` bắt lỗi.
   - Chọn **[4] Atomic Mode:** Cũng 5 triết gia đó nhưng dùng 1 lệnh `semop(nsops=2)` -> ăn xong 100%, 0 deadlock, 0 va chạm đũa!
   - Chọn **[7] Demo 5 (`SEM_UNDO` vs `SIGKILL`):** Điểm nhấn ăn điểm tuyệt đối! Bắn `kill -9` tiến trình đang giữ khóa -> POSIX & SysV thường bị treo, còn `SysV + SEM_UNDO` được nhân Linux tự khôi phục trong 0.00 ms!
4. **Phút 5–7 (Chứng minh IPC giữa các tiến trình ĐỘC LẬP — mở 2–3 cửa sổ Terminal):**
   - Terminal 1: `./bin/sem_pool init --pool live --slots 2 --backend posix-named` rồi `./bin/sem_pool monitor --pool live`.
   - Terminal 2 & 3: Chạy 3 lệnh `./bin/sem_pool worker --pool live --id W1/W2/W3 --hold 6000` -> W3 tự chặn đợi, đồng thời chạy `./bin/sem_inspect` và `ls -la /dev/shm/sem.*` để cho thấy object sống trong hệ điều hành!
   - Dọn dẹp bằng `./bin/sem_pool destroy --pool live --backend posix-named`.
5. **Phút 7–9 (Benchmark & Biểu đồ):**
   - Chọn **[9] Demo 7 (Benchmark)** hoặc mở `benchmarks/ipc_semaphore_benchmark.png` phân tích sự khác biệt giữa System V (~343 ns) và POSIX/Custom Futex (~15–19 ns).

---

## PHẦN D — CÂU HỎI PHẢN BIỆN THƯỜNG GẶP & CÂU TRẢ LỜI CHUẨN KERNEL

1. **Hỏi: Tại sao POSIX Semaphore nhanh hơn System V tới ~20 lần khi không tranh chấp?**
   - *Đáp:* System V `semop()` luôn thực hiện system call đi vào nhân Linux kể cả khi tài nguyên đang rảnh. Ngược lại, POSIX Semaphore (và Custom Futex Semaphore của nhóm) dùng chỉ thị nguyên tử CPU ở User Space để giảm bộ đếm khi `val > 0` mà không hề gọi syscall; chỉ khi `val == 0` mới gọi `futex(FUTEX_WAIT)` để ngủ.
2. **Hỏi: Trong Custom Futex Semaphore, tại sao phải dùng `FUTEX_WAIT` thay vì `FUTEX_WAIT_PRIVATE`?**
   - *Đáp:* `FUTEX_WAIT_PRIVATE` chỉ băm theo `(mm_struct, virtual_address)` trong cùng một tiến trình (cho `pthread`). Trong IPC đa tiến trình, hai tiến trình `mmap()` cùng một vùng nhớ chia sẻ nhưng nhận **địa chỉ ảo khác nhau**. Dùng `FUTEX_WAIT` (non-private) buộc nhân Linux băm theo **trang vật lý / inode** chung nên các tiến trình khác nhau mới gặp nhau trên cùng hàng đợi ngủ.
3. **Hỏi: Nếu tách riêng 2 biến `atomic_int count` và `atomic_int waiters` trong futex semaphore thì có lỗi gì?**
   - *Đáp:* Dễ xảy ra **Lost Wakeup**: Tiến trình A đọc `count == 0`, trước khi kịp tăng `waiters`, tiến trình B gọi `post()` tăng `count` lên 1 và thấy `waiters == 0` nên không gọi `FUTEX_WAKE`. Khi gộp chung cả `waiters` (32 bit cao) và `count` (32 bit thấp) vào **một biến `atomic_uint_fast64_t` duy nhất**, mọi thao tác CAS/`fetch_add` đều có thứ tự toàn phần duy nhất trên cùng một ô nhớ, triệt tiêu hoàn toàn lost wakeup.
4. **Hỏi: Tại sao `sem_init(&sem, 1, val)` đặt trong biến toàn cục không chạy được sau `fork()`?**
   - *Đáp:* Vì sau `fork()`, Linux áp dụng **Copy-on-Write (CoW)**: ngay khi một tiến trình ghi vào `sem_t` trong vùng nhớ thường, nhân sẽ tách thành 2 trang vật lý riêng biệt! Để dùng POSIX Unnamed Semaphore giữa nhiều tiến trình, `sem_t` bắt buộc phải nằm trong vùng nhớ chia sẻ `MAP_SHARED` (`shm_open` + `mmap`) và tham số `pshared = 1`.
5. **Hỏi: Khi nào nên dùng System V Semaphore thay vì POSIX Semaphore?**
   - *Đáp:* Khi ứng dụng cần (1) **tự động phục hồi khóa bằng `SEM_UNDO`** khi worker có nguy cơ bị `SIGKILL`/crash đột ngột, (2) **giao dịch nguyên tử trên nhiều semaphore cùng lúc** (`semop` với `nsops > 1`), hoặc (3) **Wait-For-Zero (`sem_op == 0`)**. Mọi trường hợp thông thường khác nên dùng POSIX Semaphore vì hiệu năng cao hơn nhiều và khởi tạo nguyên tử an toàn.
