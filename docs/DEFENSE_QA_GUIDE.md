# Tài liệu Ôn Bảo vệ & Bộ Câu hỏi Phản biện (Nhóm 4 Thành viên)

Tài liệu này giúp từng thành viên nắm chắc **100% các file mã nguồn trong dự án** (~3.300 dòng C11) và trả lời tự tin mọi câu hỏi chi tiết của giảng viên môn Lập trình Hệ thống (NetBSD).

---

## 1. Phân chia Phần Trình bày & Nắm Code (4 Thành viên — 15 Slide Liền mạch)

Thứ tự nói **liền mạch 1 lượt mỗi người** (không chuyền mic qua lại), mỗi thành viên đều có **phần lõi/kỹ thuật trên slide riêng** + **demo chạy trực tiếp trên NetBSD 11.0**:

| Thành viên | Phần phụ trách trình bày | Các file cần đọc kỹ (Số dòng) | Lệnh Demo trực tiếp (NetBSD) | Slide liền mạch |
| :--- | :--- | :--- | :--- | :--- |
| **Thành viên 1 (Nhóm trưởng)** | Mở đầu đề tài, kiến trúc 3 tầng C11, Race Condition, bộ hàm API dùng chung `ipc_sem_t` + so sánh 3 backend & An toàn hệ thống (`SIGKILL SEM_UNDO`) | `common.{h,c}`, `ipc_sem.{h,c}`, `demo_race.c`, `demo_crash_undo.c`, `Makefile` (**1.032 dòng · 28,2%**) | `make demo-race` & `make demo-crash` | **Slide 1 – 5** |
| **Thành viên 2** | Cài đặt chi tiết **POSIX Named & Unnamed Semaphore** (`_ksem`, `shm_open + mmap`) + 2 bài toán hàng đợi hữu hạn: Producer–Consumer & Sleeping Barber | `posix_sem.{h,c}`, `demo_prodcons.c`, `demo_barber.c` (**811 dòng · 22,2%**) | `make demo-prodcons` & `make demo-barber` | **Slide 6 – 8** |
| **Thành viên 3** | Cài đặt chi tiết **System V Semaphore** (`ftok/semget/semctl`, wrapper `IPC_NOWAIT + nanosleep` trên NetBSD) + chống Starvation (Readers–Writers Turnstile), phá Deadlock (Dining `nsops=2`) & Wait-For-Zero | `sysv_sem.{h,c}`, `demo_rw.c`, `demo_sysv_atomic.c` (**866 dòng · 23,7%**) | `./bin/demo_rw --backend sysv`, `make demo-dining`, `./bin/demo_sysv_atomic --mode barrier` | **Slide 9 – 12** |
| **Thành viên 4** | Thực nghiệm **Benchmark 3 backend trên NetBSD 11.0** (`getrusage` CPU, Fast-Path, Ping-Pong, mở rộng 2→12 tiến trình), kiểm thử tự động 10/10, kiểm tra `ipcs -s` & Kết luận | `demo_bench.c`, `test_suite.c`, `plot_benchmarks.py` (**948 dòng · 25,9%**) | `make bench`, `make test` & `ipcs -s` | **Slide 13 – 15** |

---

## 2. Top 12 Câu hỏi Giảng viên Rất Hay Hỏi (Kèm Câu trả lời Ngắn gọn, Chính xác)

### Câu 1: Khác nhau cơ bản giữa System V Semaphore và POSIX Semaphore là gì?
- **System V (`semget`/`semop`/`semctl`):**
  - Quản lý theo **tập hợp (array) nhiều semaphore** trong một `semid` (định danh qua `key_t` từ `ftok`).
  - Hỗ trợ **3 tính năng độc quyền**: thao tác gộp nguyên tử nhiều semaphore (`nsops > 1`), chờ về 0 (`sem_op == 0`), và tự động hoàn tác khi tiến trình chết đột ngột (`SEM_UNDO`).
  - Nhược điểm: API rườm rà, chậm hơn (~469 ns trên NetBSD), chịu giới hạn bảng nhân mặc định `SEMMNI = 10`.
- **POSIX (`sem_open` / `sem_init`):**
  - Mỗi lệnh chỉ thao tác trên **1 semaphore duy nhất** (`+1` hoặc `-1`), API gọn và hiện đại hơn.
  - Trên NetBSD 11.0 nhanh hơn System V **2.7–2.85×** (~165–171 ns) do dùng cơ chế nhân `_ksem` nhẹ hơn.
  - Nhược điểm: **Không có `SEM_UNDO`** — nếu tiến trình giữ khóa bị `kill -9`, khóa bị kẹt ở `0` vĩnh viễn.

### Câu 2: Phân biệt POSIX Named Semaphore và POSIX Unnamed Semaphore?
- **POSIX Named (`sem_open("/ten", O_CREAT, 0666, val)`):** Có tên toàn cục nên **hai tiến trình hoàn toàn độc lập** (không cần `fork()`) chỉ cần mở đúng tên là đồng bộ được ngay. Thu dọn bằng `sem_close()` + `sem_unlink()`.
- **POSIX Unnamed (`sem_init(sem, pshared=1, val)`):** Không có tên; để nhiều tiến trình dùng chung, biến `sem_t` **bắt buộc phải đặt trong vùng nhớ chia sẻ** (`shm_open` + `ftruncate` + `mmap(MAP_SHARED)`), như nhóm cài đặt trong `posix_unnamed_sem_create()` (`src/core/posix_sem.c`). Thu dọn bằng `sem_destroy()` + `munmap()` + `shm_unlink()`.

### Câu 3: Trong `demo_race.c`, tại sao trên máy ảo 1 CPU nhóm lại gọi `sched_yield()` ở pha không khóa?
- Vì trên máy ảo VirtualBox chỉ có **1 vCPU**, vòng lặp tăng biến đếm đơn giản chạy rất nhanh (chỉ ~1.3 ms) nên tiến trình đầu tiên có thể chạy xong trọn vẹn 15.000 vòng trong 1 lát thời gian (time slice) trước khi bộ lập lịch NetBSD chuyển sang tiến trình khác.
- Gọi `sched_yield()` định kỳ giữa `LOAD` và `STORE` mô phỏng tình huống hệ điều hành ngắt/chuyển ngữ cảnh (preemption) đúng lúc tiến trình đang nằm trong vùng găng (Critical Section), làm lộ rõ hiện tượng mất cập nhật (**83.3% dữ liệu bị ghi đè** khi thiếu Semaphore, trong khi có Semaphore giữ nguyên `90,000/90,000`).

### Câu 4: Tại sao trong Producer–Consumer (`demo_prodcons.c`) phải gọi `wait(empty)` TRƯỚC `wait(mutex)`?
- Nếu đảo ngược (`wait(mutex)` trước rồi mới `wait(empty)`): khi bộ đệm đã **đầy** (`empty == 0`), Producer chiếm giữ `mutex` rồi đi ngủ chờ `empty`. Lúc này Consumer muốn lấy dữ liệu ra để giải phóng chỗ trống lại cần `wait(mutex)` → **cả hai chờ nhau vĩnh viễn (Deadlock)**!
- Nguyên tắc vàng: luôn chờ semaphore điều kiện (`empty`/`full`) bên ngoài, và chỉ giữ `mutex` trong đoạn đọc/ghi vùng nhớ ngắn nhất bên trong.

### Câu 5: Cơ chế Poison Pill (`item_id = -1`) trong `demo_prodcons.c` dùng để làm gì?
- Khi tất cả Producer đã sinh đủ số phần tử, tiến trình cha bơm đúng `C` gói tin đặc biệt (`item_id = -1`, mỗi Consumer 1 gói) vào hàng đợi.
- Mỗi Consumer khi đọc trúng gói `-1` sẽ tự biết đã hết việc, thoát vòng lặp và giải phóng tài nguyên sạch sẽ thay vì bị treo vĩnh viễn ở `wait(full)`.

### Câu 6: Trong Readers–Writers (`demo_rw.c`), cờ `turnstile` giải quyết Writer Starvation bằng cách nào?
- Ở mô hình **Reader-Preference (2 semaphores)**: chỉ cần còn ít nhất 1 Reader đang đọc (`read_count > 0`), Reader mới đến vẫn nhảy vào đọc ngay mà không cần chờ `rw_lock`, khiến Writer có thể phải đợi vô hạn.
- Ở mô hình **Fair Turnstile (3 semaphores)**: thêm semaphore nhị phân `turnstile = 1`. Khi Writer đến, nó khóa `turnstile` trước rồi mới chờ `rw_lock`. Các Reader đến sau buộc phải dừng trước cổng `turnstile`, nhường cho các Reader đang đọc xong hẳn thì Writer được ghi ngay lập tức.
- Ngoài ra, mỗi bản ghi DB có `checksum` cho 8 từ dữ liệu để xác nhận **0 Torn Reads** (không bao giờ đọc phải dữ liệu đang bị ghi dở).

### Câu 7: Tại sao `semop(semid, take_both, 2)` trong Dining Philosophers (`demo_sysv_atomic.c`) không bao giờ bị Deadlock?
- Deadlock cần đủ 4 điều kiện Coffman, trong đó có **Hold and Wait** (giữ đũa trái rồi chờ đũa phải).
- Khi truyền mảng 2 phần tử `ops[2]` vào một lệnh `semop(semid, ops, 2)`, nhân NetBSD thực hiện **All-or-Nothing**: hoặc cả hai đũa đều sẵn sàng để trừ cùng lúc, hoặc tiến trình đi ngủ mà **không giữ chiếc đũa nào cả** → phá vỡ hoàn toàn điều kiện Hold and Wait.

### Câu 8: `Wait-For-Zero` (`sem_op == 0`) hoạt động như thế nào?
- Trong System V, nếu `sembuf.sem_op == 0`:
  - Nếu `semval == 0`: `semop()` thành công ngay.
  - Nếu `semval > 0`: tiến trình bị nhân chặn vào hàng đợi `semzcnt` (`GETZCNT`) cho tới khi các tiến trình khác giảm `semval` về đúng `0`.
- Trong `demo_sysv_atomic.c` (Part B), Coordinator khởi tạo `semval = 4` rồi gọi `wait_zero`, chỉ tỉnh dậy khi cả 4 Worker hoàn thành khởi tạo (`sem_op = -1`).

### Câu 9: Cơ chế `SEM_UNDO` cứu hộ `SIGKILL (-9)` trong `demo_crash_undo.c` hoạt động ra sao?
- `SIGKILL` không thể bắt bằng `signal()` hay `sigaction()`, nên code userspace không thể chạy `sem_post()` để trả khóa.
- Khi gọi `semop()` kèm cờ `SEM_UNDO`, nhân NetBSD lưu một giá trị bù trừ ngược dấu (`semadj`) vào cấu trúc của tiến trình (ví dụ `sem_op = -1` thì `semadj += +1`).
- Khi tiến trình kết thúc vì bất kỳ lý do nào (kể cả `kill -9` hay segfault), hàm nhân **`semexit()`** tự động cộng `semadj` vào `semval`, trả khóa từ `0 → 1` ngay lập tức.

### Câu 10: NetBSD không có syscall `semtimedop(2)`, nhóm xử lý timeout cho System V thế nào?
- Trong `src/core/sysv_sem.c`, hàm `sysv_semtimedop_portable()` dùng `#if defined(__linux__)` gọi `semtimedop()` trực tiếp trên Linux; còn trên **NetBSD**, hàm gắn thêm cờ `IPC_NOWAIT` vào tất cả phần tử trong mảng `ops[]` rồi gọi `semop()` lặp kèm `nanosleep()` ngắn đến hết `timeout_ms` (hết giờ trả về `errno = ETIMEDOUT`).
- Cách này vẫn bảo toàn 100% tính nguyên tử **All-or-Nothing** của thao tác gộp `nsops > 1`.

### Câu 11: Tại sao vòng lặp luôn kiểm tra `while (ipc_sem_wait(s) == -1 && errno == EINTR)`?
- Khi tiến trình đang ngủ chờ trong `semop()` hoặc `sem_wait()`, nếu có tín hiệu hệ điều hành gửi tới, lời gọi hệ thống sẽ bị ngắt sớm và trả về `-1` với `errno == EINTR`. Vòng lặp `while` đảm bảo tiến trình tiếp tục chờ lại đúng quy chuẩn lập trình hệ thống UNIX/POSIX.

### Câu 12: Tại sao trên NetBSD 11.0, POSIX Semaphore nhanh hơn System V ~2.85×?
- Trên NetBSD, cả System V (`semop`) lẫn POSIX (`_ksem_wait`/`_ksem_post` trong `librt`) đều gọi vào nhân, nhưng:
  - `semop()` phải kiểm tra cả mảng `sembuf`, tra cứu quyền SysV IPC và cập nhật cấu trúc `SEM_UNDO` → tốn **14.1 ms** Kernel CPU cho 30.000 vòng (`468.7 ns/op`).
  - `_ksem` của POSIX chỉ thao tác trên một bộ đếm đơn nhẹ trong nhân → chỉ tốn **4.9–5.1 ms** Kernel CPU (`164.5–170.5 ns/op`).
- Còn ở bài test **Ping-Pong 2 tiến trình** trên máy ảo 1 vCPU, cả 3 đều khoảng **9.2–10.1 µs** vì mỗi lượt truyền tay đều buộc bộ lập lịch phải chuyển ngữ cảnh (context switch) giữa 2 tiến trình.
