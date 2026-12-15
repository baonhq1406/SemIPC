# Phân Công Nhiệm Vụ, Vai Trò & Kịch Bản Bảo Vệ Nhóm 4 Thành Viên
## Đề tài #20: Implement and Demo for Semaphores in IPC (Môn Lập trình Hệ thống — VKU)

> **Cơ cấu đóng góp chuẩn (34% – 22% – 22% – 22%):**
> - **Thành viên 1 (Nhóm trưởng — Người làm chính, 34%):** Cầm trịch kiến trúc tổng thể, tự hiện thực toàn bộ lõi **4 Backend Semaphore + 3 IPC Primitives + Lock-Free Tracer**, thiết kế lõi ứng dụng chủ lực **Self-Healing Job Cluster (`sem_jobd` + `sem_jobctl`)** và tích hợp liên kết toàn dự án.
> - **Thành viên 2, 3, 4 (mỗi thành viên 22%):** Mỗi người phụ trách trọn vẹn một phân hệ lập trình hệ thống C11 độc lập (từ **1,248 đến 2,527 dòng C11**), viết **8 trang báo cáo**, trình bày **5–6 slides** và trực tiếp điều khiển **3.5–4 phút demo** — đảm bảo **cả 4 người đều có phần trình bày sâu và đạt điểm cao đồng đều**, đồng thời làm nổi bật vai trò người làm chính của nhóm trưởng.

---

## 1. Bảng Phân Công Tổng Thể (Đưa thẳng vào Báo cáo & Slide 2)

| Thành viên | Vai trò kỹ thuật | Tỷ lệ | Mã nguồn phụ trách (`11,328` dòng tổng) | Báo cáo (~36 trang) | Slide (24 slides) | Demo trực tiếp (~16 phút) |
| :--- | :--- | :---: | :--- | :--- | :--- | :--- |
| **Thành viên 1** *(Nhóm trưởng — Làm chính)* | **Lead Systems Architect: Core IPC Engine, Custom `SYS_futex`, Primitives & Job Cluster Core** | **34%** | **3,879 dòng C11:** `common.*`, `futex_sem.*`, `sysv_sem.*`, `posix_sem.*`, `ipc_sem.*`, `sem_primitives.*`, `ipc_trace.*`, `job_cluster.h`, `sem_jobd.c`, `sem_jobctl.c`, `demo_race.c`, `demo_pitfalls.c` | **Chương 1, Chương 2 & Mục 3.4** *(~12 trang)* | **Slide 1–8** *(8 slides)* | **Phút 0:00 – 5:00:** Tổng quan kiến trúc, Lab **`64-Bit Futex`**, **`demo_race`**, **`demo_pitfalls`** (False Sharing 6–7×), và demo CLI **`sem_jobd` / `sem_jobctl`** (kiến trúc self-healing) |
| **Thành viên 2** | **Concurrency Patterns, Deadlock WFG & Crash Recovery** | **22%** | **2,527 dòng C11:** `demo_prodcons.c`, `demo_rw.c`, `demo_sysv_atomic.c`, `demo_crash_undo.c`, `demo_barber.c`, `sem_deadlock.*`, `demo_deadlock_detect.c` | **Chương 3 (Mục 3.1–3.3)** *(~8 trang)* | **Slide 9–14** *(6 slides)* | **Phút 5:00 – 9:00:** Lab **`Dining Philosophers`** (Deadlock vs Atomic `semop`), Lab **`Wait-For-Graph`** + **`demo_deadlock_detect`**, TUI **`demo_prodcons`**, **`demo_crash_undo`** (`SEM_UNDO`) |
| **Thành viên 3** | **Pure-C Web Server, Live Visualizer & OS Tools** | **22%** | **1,845 dòng C11 + 1,590 Web:** `tui.*`, `sem_ipc_studio.c`, `sem_pool.c`, `sem_inspect.c`, `sem_webd.c`, `web/index.html`, `web/logo.svg` | **Chương 3 (Mục 3.5–3.6)** *(~8 trang)* | **Slide 15–19** *(5 slides)* | **Phút 9:00 – 12:30:** Điều khiển trực tiếp Web **`#cluster`** (bấm **`SIGKILL`** + Gantt Trace + Perfetto JSON), **`#inspector`** (`SEM_INFO`, 0 leaks), và **`sem_pool`** trên 2 terminal độc lập |
| **Thành viên 4** | **Performance Engineering, Syscall Profiling & Automated QA** | **22%** | **1,248 dòng C11 + 239 Python/Bash + Build:** `demo_bench.c`, `tests/test_suite.c` (20 tests), `scripts/plot_benchmarks.py`, `scripts/syscall_audit.sh`, `Makefile`, `docs/*` | **Chương 4 & Chương 5** *(~8 trang)* | **Slide 20–24** *(5 slides)* | **Phút 12:30 – 16:00:** Web **`#benchmarks`** (3 biểu đồ + 4 PNG), **`make syscall-audit`** (`strace`), **`make test`** (20/20) & **`make asan`** |

---

## 2. Chi Tiết Nhiệm Vụ, Phần Trình Bày & Bộ Câu Hỏi Phản Biện Của Từng Thành Viên

---

### THÀNH VIÊN 1 (Nhóm trưởng — Làm chính, 34%)
**Vai trò:** *Lead Systems Architect — Core IPC Engine, Custom `SYS_futex`, Primitives & Self-Healing Job Cluster Core*

#### A. Mã nguồn sở hữu (`3,879 dòng C11` — toàn bộ xương sống dự án)
1. **Lõi 4 Backend Semaphore & Trừu tượng đa hình (`1,634 dòng C11`):**
   - `include/common.h`, `src/core/common.c`: `CLOCK_MONOTONIC`, FNV-1a `ftok`, non-`SA_RESTART` signal handlers.
   - `include/futex_sem.h`, `src/core/futex_sem.c`: Tự hiện thực Process-Shared Counting Semaphore từ đầu bằng `SYS_futex` — bố cục **2 cache line 64-byte (`_Alignas(64)`)**, thanh ghi nguyên tử 64-bit `state = [nwaiters:32 | value:32]`, **adaptive spin `64×PAUSE`** (`~0.26–0.28 µs`), `futex_sem_post_n()` đánh thức hàng loạt 1 syscall, khắc phục race glibc BZ #12674.
   - `include/sysv_sem.h`, `src/core/sysv_sem.c`: System V semaphore set, atomic batch `semop`, `semtimedop` (`EAGAIN → ETIMEDOUT`), `SEM_UNDO`, Wait-For-Zero, và `sysv_sem_open_or_create_safe()` (bắt tay `sem_otime != 0` theo TLPI Ch. 47.7).
   - `include/posix_sem.h`, `src/core/posix_sem.c`: POSIX Named (`/dev/shm/sem.*`) và Unnamed (`sem_init(pshared=1)` trên `MAP_SHARED`).
   - `include/ipc_sem.h`, `src/core/ipc_sem.c`: Lớp trừu tượng thống nhất cho phép chuyển đổi 4 backend bằng cờ `--backend`.
2. **Thư viện 3 IPC Primitives & Lock-Free Event Tracer (`760 dòng C11`):**
   - `include/sem_primitives.h`, `src/core/sem_primitives.c`: `ipc_barrier_t` (2 pha tái sử dụng), `ipc_rwlock_t` (Fair Turnstile chống Writer Starvation), `ipc_ringbuf_t` (Shared Memory Ring Buffer).
   - `include/ipc_trace.h`, `src/core/ipc_trace.c`: Ghi sự kiện nano-giây lock-free (`atomic_fetch_add`) và xuất định dạng **Chrome Trace / Perfetto JSON**.
3. **Lõi Ứng dụng chủ lực Self-Healing Job Cluster (`801 dòng C11`):**
   - `include/job_cluster.h`, `src/apps/sem_jobd.c`, `src/apps/sem_jobctl.c`: Thiết kế cụm Master + 4 Worker tiến trình thật kết hợp cả 4 lớp IPC (`ipc_ringbuf_t` + `ipc_rwlock_t` + `ipc_trace_t` + **System V `SEM_UNDO` Worker Lease**). Khi worker bị `SIGKILL`, nhân Linux tự thu hồi lease, Master phát hiện qua `waitpid(WNOHANG)`, đẩy lại `in_flight_job` vào hàng đợi (`attempt = 2`) và tự `fork()` worker thay thế.
4. **2 Demo nền tảng & chuyên sâu hệ thống (`583 dòng C11`):**
   - `src/demos/demo_race.c` (Demo 1: Race Condition 4 backend) và `src/demos/demo_pitfalls.c` (Demo 10: TLPI `sem_otime`, PostgreSQL 64B False Sharing nhanh hơn 6–7×, `SIGALRM EINTR`).

#### B. Báo cáo & Slide phụ trách
- **Báo cáo (~12 trang):** Chương 1 (Tổng quan IPC & Bài toán đồng bộ) + Chương 2 (Kiến trúc System V / POSIX / `futex(2)`, thiết kế Custom Futex 64-bit, 3 IPC Primitives, bài học TLPI / glibc / PostgreSQL) + Chương 3 — Mục 3.4 (Thiết kế lõi ứng dụng Self-Healing Job Cluster & Lock-Free Tracer).
- **Slide 1–8 (8 slides):** Giới thiệu nhóm & phân công → Bài toán Race Condition → Kiến trúc tổng thể 4 lớp của `libsemipc` → So sánh 4 Backend → Thanh ghi 64-bit `[nwaiters|value]` & 3 tầng Fast/Spin/Futex → 3 IPC Primitives tái sử dụng → Bẫy `sem_otime` & False Sharing 64B → Kiến trúc lõi Self-Healing Job Cluster (`sem_jobd` + `SEM_UNDO` lease).

#### C. Kịch bản Demo trực tiếp (Phút 0:00 – 5:00)
1. Mở sẵn Web UI **`http://127.0.0.1:8787/#overview`**: giới thiệu nhanh bảng **Backend Matrix** và kiến trúc 4 backend dùng chung 1 API.
2. Vào **`#lab` → Tab `64-Bit Futex`**:
   - Bấm **`Acquire (wait)`** 2 lần (Tier 1 · Fast Path `0 syscall`), bấm **`Spin Hit`** (Tier 2 · `64×PAUSE ~0.28 µs`), bấm **`Acquire (wait)`** 2 lần nữa (Tier 3 · `nwaiters=2`, `FUTEX_WAIT`), rồi bấm **`Batch Wake (+3)`** (1 syscall `FUTEX_WAKE` đánh thức toàn bộ).
3. Chạy **`1. Race Condition` (`demo_race`)** và **`10. TLPI & False Sharing` (`demo_pitfalls`)** (trên `#demos` hoặc Terminal):
   - Chỉ rõ Phase A mất dữ liệu (`MaxCS = 8`, `CORRUPT!`), cả 4 backend chính xác 100%.
   - Chỉ rõ **False Sharing 64B** (`SemTPadded` kiểu PostgreSQL) nhanh hơn **6–7×** so với mảng `sem_t[4]` liền nhau.
4. Giới thiệu ngắn sơ đồ vòng đời **Self-Healing Job Cluster (`sem_jobd`)** trước khi bàn giao sang Thành viên 2 (và phối hợp giải thích cơ chế nhân khi Thành viên 3 bấm nút `SIGKILL` trực tiếp trên Web UI ở phút 9:00).

#### D. Câu hỏi phản biện trọng tâm dành cho Nhóm trưởng (TV1)
1. **Tại sao phải dùng `FUTEX_WAIT` thay vì `FUTEX_WAIT_PRIVATE`?**
   - *Trả lời:* `FUTEX_WAIT_PRIVATE` chỉ băm theo `(mm_struct, địa chỉ ảo)` trong 1 tiến trình. Trong IPC đa tiến trình, 2 tiến trình `mmap()` cùng vùng nhớ chia sẻ nhận 2 địa chỉ ảo khác nhau nên bắt buộc dùng `FUTEX_WAIT` (non-private) để nhân Linux băm theo **trang vật lý / inode** chung.
2. **Tại sao gộp `nwaiters` và `value` vào 1 biến 64-bit duy nhất thay vì 2 biến `atomic_int`?**
   - *Trả lời:* Tách 2 biến dễ dính **Lost Wakeup** (tiến trình ngủ đọc `value == 0` rồi bị preempt trước khi tăng `waiters`; tiến trình `post` thấy `waiters == 0` nên bỏ qua `FUTEX_WAKE`). Gộp vào 1 từ 64-bit đảm bảo mọi CAS/`fetch_add` có thứ tự nguyên tử toàn phần duy nhất.
3. **Trong `sem_jobd`, vì sao vừa dùng POSIX/Futex cho Ring Buffer vừa dùng thêm System V `SEM_UNDO` cho Worker Lease?**
   - *Trả lời:* Thiết kế lai (hybrid) tận dụng đúng ưu điểm của từng chuẩn: Ring Buffer nóng cần tốc độ hàng triệu msg/s nên dùng **Custom Futex / POSIX**, còn Worker Lease cần khả năng **nhân Linux tự thu hồi khóa khi worker bị `SIGKILL (-9)`** mà chỉ **System V `SEM_UNDO`** mới làm được.
4. **False Sharing 64-byte trong `demo_pitfalls` và cách tránh trong `futex_sem_t` là gì?**
   - *Trả lời:* Một cache line x86_64 dài 64B, còn `sem_t` chỉ 32B nên 2 semaphore nằm sát nhau chung 1 cache line gây MESI cache-line bouncing (chậm 6–7×). Nhóm dùng `_Alignas(64)` để đệm `SemTPadded` và tách riêng cache line `state` nóng khỏi cache line bộ đếm thống kê trong `futex_sem_t`.

---

### THÀNH VIÊN 2 (22%) — Concurrency Patterns, Wait-For-Graph Deadlock Detector & Crash Recovery

#### A. Mã nguồn sở hữu (`2,527 dòng C11`)
- `src/demos/demo_prodcons.c` (555 dòng): Producer-Consumer đa tiến trình + Poison Pill + kiểm chứng toàn vẹn `Sum + XOR + checksum`.
- `src/demos/demo_rw.c` (484 dòng): So sánh Reader-Preference (2 sem — Writer Starvation) vs Fair Turnstile (3 sem) + kiểm tra 0 Torn Read.
- `src/demos/demo_sysv_atomic.c` (371 dòng): Dining Philosophers (`semop(nsops=2)` nguyên tử vs `--mode deadlock`) + Wait-For-Zero Barrier (`sem_op == 0`).
- `src/demos/demo_crash_undo.c` (201 dòng): Thực nghiệm `SIGKILL (-9)` & cơ chế hạt nhân Linux `exit_sem()` của `SEM_UNDO`.
- `src/demos/demo_barber.c` (387 dòng): Sleeping Barber đa tiến trình (3 semaphore + phòng chờ giới hạn).
- `include/sem_deadlock.h` (49 dòng), `src/core/sem_deadlock.c` (240 dòng), `src/demos/demo_deadlock_detect.c` (240 dòng): **Wait-For-Graph Deadlock Detector** (DFS 3 màu tìm chu trình trên Shared Memory, chọn nạn nhân trẻ nhất theo mô hình `deadlock.c` của PostgreSQL, gửi `SIGUSR1` rollback và chạy lại thành công).

#### B. Báo cáo & Slide phụ trách
- **Báo cáo (~8 trang):** Chương 3 (Mục 3.1–3.3): 4 bài toán đồng bộ kinh điển, 3 sức mạnh độc quyền của System V (`semop` nguyên tử, Wait-For-Zero, `SEM_UNDO`), và thuật toán phát hiện & giải cứu Deadlock (Wait-For-Graph DFS).
- **Slide 9–14 (6 slides):** Producer-Consumer & Poison Pill → Fair Turnstile chống Writer Starvation → Atomic `semop(nsops=2)` vs Deadlock → Wait-For-Zero & Sleeping Barber → Cơ chế `SEM_UNDO` (`semadj` / `exit_sem()`) → Wait-For-Graph DFS & `SIGUSR1` Victim Rollback.

#### C. Kịch bản Demo trực tiếp (Phút 5:00 – 9:00)
1. Trên Web UI **`#lab` → `Dining Philosophers`**: đổi sang **`Naive (Deadlock)`** cho cả lớp thấy 5 triết gia khóa cứng màu đỏ, sau đó đổi về **`Atomic (nsops = 2)`** chạy trơn tru 0 deadlock.
2. Chuyển sang **`#lab` → `Wait-For-Graph`**: bấm tuần tự bước `1 → 2 → 3 (DFS Cycle) → 4 (SIGUSR1 Rollback) → 5 (Complete)`, rồi bấm ngay nút **`Run C Binary`** chạy thật `demo_deadlock_detect` trên 3 tiến trình Linux thật.
3. Chạy **`5. SIGKILL & SEM_UNDO`** (`demo_crash_undo`) chứng minh POSIX treo vĩnh viễn còn SysV hồi phục `0.00 ms`, và mở nhanh **`2. Producer-Consumer`** trên Terminal (`./bin/sem_ipc_studio` bấm `[2]`) để khoe Live TUI + `Sum MATCH / XOR MATCH`.

#### D. Câu hỏi phản biện dành riêng cho Thành viên 2
1. **Vì sao `SEM_UNDO` vẫn hoạt động dù `SIGKILL (-9)` không cho tiến trình chạy signal handler?**
   - *Trả lời:* Nhân Linux lưu danh sách `sem_undo` (`semadj`) ngay trong `task_struct` của tiến trình. Khi tiến trình chết vì bất cứ lý do gì, hàm nhân `exit_sem()` tự động hoàn tác `semadj` vào `semval` và đánh thức tiến trình chờ.
2. **Semaphore `turnstile` chống Writer Starvation trong Readers-Writers bằng cách nào?**
   - *Trả lời:* Writer khóa `turnstile` trước khi chờ `rw_lock`, khiến mọi Reader đến sau phải xếp hàng sau `turnstile` thay vì chen ngang vô hạn.
3. **Tại sao `semop(semid, ops, 2)` phá vỡ được deadlock của Triết gia ăn tối?**
   - *Trả lời:* Phá vỡ điều kiện *Hold and Wait* của Coffman: chỉ trừ cả 2 đũa nếu cả 2 đều `>= 1`, ngược lại không giữ chiếc nào.
4. **Trong Wait-For-Graph, vì sao chọn tiến trình trẻ nhất (Youngest Victim) để gửi `SIGUSR1`?**
   - *Trả lời:* Tiến trình vào sau cùng thường tốn ít công xử lý nhất nên chi phí hủy và chạy lại thấp nhất, tránh làm đói tiến trình chạy lâu.

---

### THÀNH VIÊN 3 (22%) — Pure-C Web Server, Live Visualizer & OS Tools

#### A. Mã nguồn sở hữu (`1,845 dòng C11 + 1,590 dòng Web`)
- `src/tools/sem_webd.c` (811 dòng C11): Máy chủ **HTTP/1.1 viết hoàn toàn bằng C11 + POSIX Socket (`AF_INET`, 0 thư viện ngoài)**, cung cấp REST API JSON (`/api/cluster/*`, `/api/inspect`, `/api/trace`, `/api/trace/download`, `/api/demo/*`, `/api/benchmarks`, `/logo.svg`), chạy binary C bất đồng bộ qua `fork() + pipe() + execv() + pthread`.
- `src/tools/sem_inspect.c` (188 dòng C11): Công cụ truy vấn trực tiếp bảng nhân Linux bằng `semctl(SEM_INFO / SEM_STAT)` (không gọi shell `ipcs`) và quét `/dev/shm`.
- `src/tools/sem_pool.c` (372 dòng C11): Công cụ quản lý bể tài nguyên giữa **các tiến trình độc lập không dùng `fork()`** (kết nối qua `ftok` / `/dev/shm`), hỗ trợ `--try` (`EAGAIN`) và `--timeout` (`ETIMEDOUT`).
- `include/tui.h` (49), `src/core/tui.c` (193), `src/tools/sem_ipc_studio.c` (232): Engine giao diện Terminal chống nhấp nháy (single-write buffer + căn cột UTF-8) và Menu tương tác hợp nhất `make run`.
- `web/index.html` (1,579 dòng) & `web/logo.svg` (11 dòng): Giao diện Web tối giản 6 màn hình hoạt động 100% offline + Logo vector *Semaphore Signal Gate*.

#### B. Báo cáo & Slide phụ trách
- **Báo cáo (~8 trang):** Chương 3 (Mục 3.5–3.6): Thiết kế công cụ hệ thống (`sem_inspect`, `sem_pool` cho tiến trình độc lập), kiến trúc máy chủ HTTP/1.1 thuần C (`sem_webd`), engine TUI và hệ thống trực quan hóa Web offline.
- **Slide 15–19 (5 slides):** IPC giữa tiến trình độc lập không `fork()` (`sem_pool`) → Truy vấn nhân Linux trực tiếp `SEM_INFO`/`SEM_STAT` (`sem_inspect`) → Kiến trúc HTTP/1.1 Server thuần C (`sem_webd`, `fork/pipe/execv`) → Thiết kế giao diện Web tối giản & Gantt Trace Canvas → Quy trình điều khiển & giám sát thời gian thực.

#### C. Kịch bản Demo trực tiếp (Phút 9:00 – 12:30) — *Màn demo tương tác ấn tượng nhất!*
1. Trên Web UI **`#cluster` (Job Cluster)**:
   - Bấm **`Start Cluster`** → **`Submit 12 Jobs`** → chỉ 32 ô Ring Buffer (`H/T`) và 4 Worker tiến trình Linux thật đang chạy.
   - Bấm nút đỏ **`SIGKILL`** trên `Worker #0` (hoặc **`Crash Job (SIGKILL)`**): chỉ thẳng Worker PID cũ chết, Master tự sinh PID mới (`crashes 1`), bảng **Completed Jobs** hiện `2 (retry)`, và biểu đồ **Event Timeline** hiện chấm đỏ (`CRASH_KILL`) + chấm tím (`UNDO_RECOVER`) — rê chuột xem tooltip + tải **Perfetto JSON**.
2. Chuyển sang **`#inspector` (Kernel Inspector)**: cho giảng viên thấy bảng `SEMID` và `/dev/shm` đang sống thật trong nhân Linux; sau đó bấm **`Stop`** ở Cluster → quay lại `#inspector` xác nhận **`None (0 leaks)`**.
3. *(Chứng minh tiến trình độc lập trên 2 cửa sổ Terminal)*: chạy nhanh `./bin/sem_pool init/monitor` ở Terminal 1 và 3 tiến trình `./bin/sem_pool worker` ở Terminal 2 (chứng minh IPC không cần `fork()`), rồi `destroy`.

#### D. Câu hỏi phản biện dành riêng cho Thành viên 3
1. **Hai tiến trình hoàn toàn độc lập không dùng `fork()` làm sao truy cập đúng cùng một Semaphore?**
   - *Trả lời:* System V dùng chung khóa `key_t` (tính từ tên pool bằng FNV-1a/`ftok`) rồi gọi `semget()`; POSIX Named / Custom Futex mở chung đường dẫn tệp trong `/dev/shm` rồi `mmap(MAP_SHARED)`.
2. **`sem_inspect` đọc thông tin semaphore của hệ điều hành bằng cách nào mà không gọi lệnh `ipcs`?**
   - *Trả lời:* Gọi trực tiếp syscall `semctl(0, 0, SEM_INFO, &info)` để lấy `maxid` và giới hạn hạt nhân (`SEMMNI`, `SEMMSL`), rồi duyệt `semctl(idx, 0, SEM_STAT, &ds)` để lấy `semid`, `GETVAL`, `GETNCNT`, `GETZCNT`, `GETPID`.
3. **Trong `sem_webd`, làm sao vừa chạy binary C kéo dài vài giây vừa không làm đơ các request HTTP khác?**
   - *Trả lời:* Tạo `pipe()`, `fork()` + `dup2()` chuyển `stdout`/`stderr` của tiến trình con vào pipe rồi `execv()`; một luồng `pthread` nền đọc pipe vào buffer có mutex bảo vệ trong khi server vẫn trả `/api/demo/status` và `/api/inspect` bình thường.
4. **Vì sao nhóm tự viết HTTP server bằng C (`sem_webd`) thay vì dùng Node.js hay Python Flask?**
   - *Trả lời:* Đúng tinh thần môn Lập trình Hệ thống (0 thư viện ngoài, chạy hoàn toàn offline trên mọi máy Linux có GCC) và gọi trực tiếp được các hàm C `semctl(SEM_INFO)`, `mmap()` đọc `ipc_trace_t` và `job_cluster_t` mà không cần lớp trung gian.

---

### THÀNH VIÊN 4 (22%) — Performance Engineering, Kernel Syscall Profiling & Automated QA

#### A. Mã nguồn sở hữu (`1,248 dòng C11 + 239 dòng Python/Bash + Build & Docs`)
- `src/demos/demo_bench.c` (405 dòng C11): Bộ đo hiệu năng 4 kịch bản bằng `CLOCK_MONOTONIC` & `getrusage(RUSAGE_SELF)` (Uncontended + User/Kernel CPU, Ping-Pong Wakeup, Contention Scaling 2→12 tiến trình, 2P/2C Ring-Buffer IPC, xuất CSV).
- `tests/test_suite.c` (843 dòng C11): Bộ **20 bài kiểm thử tự động toàn diện** (4 backend, `ETIMEDOUT`, 400k stress test, atomic batch, Wait-For-Zero, `SEM_UNDO`, Barrier, Fair RWLock, RingBuffer, Perfetto JSON, Barber, Self-Healing Cluster, HTTP API `sem_webd`, `post_n`, TLPI `sem_otime`, WFG Deadlock, Pitfalls, và Test #20 kiểm tra **0 IPC leaks**).
- `scripts/syscall_audit.sh` (51 dòng Bash): Kiểm toán trực tiếp bằng `strace -c` chứng minh **40,000 `semtimedop` syscalls** (System V) vs **0 syscalls** (POSIX & Custom Futex).
- `scripts/plot_benchmarks.py` (188 dòng Python): Tự động vẽ 4 biểu đồ PNG chất lượng cao (`benchmarks/*.png`).
- `Makefile` & cấu hình kiểm toán bộ nhớ **ASan / UBSan / LeakSanitizer (`make asan`)** + hệ thống tài liệu (`README.md`, `docs/*`).

#### B. Báo cáo & Slide phụ trách
- **Báo cáo (~8 trang):** Chương 4 (Thực nghiệm, 4 biểu đồ Benchmark, phân tích User vs Kernel CPU, bằng chứng `strace`, giải thích đường cong scaling 2→12 tiến trình) + Chương 5 (20/20 Tests, ASan/UBSan, Bảng khuyến nghị chọn công nghệ & Kết luận).
- **Slide 20–24 (5 slides):** Phương pháp đo (`CLOCK_MONOTONIC`, `getrusage`, `strace`) → Biểu đồ Uncontended & User vs Kernel CPU + `strace` 40.000 vs 0 syscalls → Ping-Pong `0.28 µs` (nhanh hơn 14×) & Scaling 2→12 tiến trình → Kết quả 20/20 Tests & ASan/UBSan (0 lỗi, 0 leaks) → Bảng khuyến nghị chọn Semaphore thực tế & Kết luận.

#### C. Kịch bản Demo trực tiếp (Phút 12:30 – 16:00)
1. Trên Web UI **`#benchmarks`**: giải thích trực tiếp 3 biểu đồ live + bảng kết quả:
   - System V tốn `~34.7 ms` Kernel CPU trong khi POSIX & Custom Futex tốn `0.0 ms`.
   - Custom Futex Ping-Pong đạt **`~0.26–0.28 µs`** (nhanh hơn **~14×** glibc POSIX nhờ `64×PAUSE` adaptive spin) và đứng #1 trên Ring-Buffer 2P/2C.
2. Chạy 3 lệnh kiểm chứng trên Terminal Linux thật:
   ```bash
   make syscall-audit   # strace: System V = 40,000 semtimedop syscalls vs POSIX/Futex = 0!
   make test            # 20 / 20 PASSED (100%) + Test #20 xác nhận 0 IPC leaks!
   make asan            # ASan + UBSan + LeakSanitizer: 0 lỗi bộ nhớ, 0 UB, 0 leaks!
   ```
3. Trình bày Slide kết luận (ma trận chọn System V vs POSIX vs Custom Futex) và kết thúc bài thuyết trình.

#### D. Câu hỏi phản biện dành riêng cho Thành viên 4
1. **Tại sao đo benchmark phải dùng `CLOCK_MONOTONIC` thay vì `gettimeofday()`?**
   - *Trả lời:* `gettimeofday()`/`CLOCK_REALTIME` có thể nhảy lùi khi đồng bộ giờ NTP làm sai lệch phép đo; `CLOCK_MONOTONIC` tăng đơn điệu tuyệt đối ở mức nano-giây.
2. **Vì sao Custom Futex Ping-Pong (`0.26–0.28 µs`) nhanh hơn cả glibc POSIX (`~4 µs`) gấp 14 lần?**
   - *Trả lời:* `glibc` đi thẳng vào `FUTEX_WAIT` khi `value == 0` (tốn context switch ~4 µs), còn Custom Futex có tầng **Adaptive Spin (`64×PAUSE`)** nên tiến trình kia kịp `post()` ngay trên core CPU khác mà không cần ngủ vào nhân.
3. **Tại sao khi tăng số tiến trình tranh chấp 2 → 4 → 8 → 12, thông lượng của Futex lại giảm dần?**
   - *Trả lời:* Do **Cache-Line Bouncing (giao thức MESI)**: 8–12 core cùng thực thi `LOCK CMPXCHG` vào 1 cache line 64B duy nhất khiến phần cứng liên tục trao đổi quyền ghi độc quyền qua bus L3.
4. **`make asan` phát hiện được lỗi gì ngoài `-Wall -Wextra -Werror`?**
   - *Trả lời:* Phát hiện lỗi runtime: tràn bộ đệm heap/stack, use-after-free, Undefined Behavior (nhất là dịch bit 64-bit), và rò rỉ bộ nhớ heap (`LeakSanitizer`).

---

## 3. Kịch Bản Chuyển Tiếp Giữa 4 Thành Viên (16 Phút Trơn Tru)

- **Chuẩn bị trước 2 phút:** Mở sẵn 1 trình duyệt tại `http://127.0.0.1:8787/` (từ `make web`) và 1 cửa sổ Terminal tại `sem_ipc_project/`.
- **Chuyển giao 1 câu mượt mà:**
  1. **TV1 (Nhóm trưởng) → TV2 (Phút 5:00):** *"Trên nền 4 backend lõi và bộ tối ưu False Sharing vừa trình bày, mời Thành viên 2 demo cách giải quyết 4 bài toán đồng bộ kinh điển và bộ phát hiện Deadlock Wait-For-Graph."*
  2. **TV2 → TV3 (Phút 9:00):** *"Từ cơ chế `SEM_UNDO` tự thu hồi khóa vừa thấy, nhóm em đã tích hợp vào ứng dụng Self-Healing Job Cluster (`sem_jobd`). Mời Thành viên 3 trình diễn trực tiếp trên Web Server thuần C, soi nhân Linux và chạy tiến trình độc lập."*
  3. **TV3 → TV4 (Phút 12:30):** *"Sau phần trực quan hóa thời gian thực, mời Thành viên 4 chứng minh định lượng hiệu năng qua Benchmark, `strace` và bộ 20 bài kiểm thử tự động."*
- **Nguyên tắc Q&A:** Câu hỏi thuộc module nào thì người phụ trách file đó trả lời trước để ăn trọn điểm cá nhân; riêng các câu hỏi tổng hợp liên module hoặc kiến trúc tổng thể, **Nhóm trưởng (TV1)** đứng ra tổng kết để khẳng định vai trò dẫn dắt chính.
