# Hướng dẫn Biên dịch & Chạy Trực tiếp trên NetBSD 10 / 11

Tài liệu này tổng hợp các lệnh thực hành chuẩn trên máy ảo **NetBSD 11.0-amd64** (VirtualBox) cho Đề tài #20: *Implement and Demo for Semaphores in IPC*.

---

## 1. Yêu cầu Môi trường trên NetBSD

- Trình biên dịch C (`cc` / `gcc`, cài sẵn trong bộ `comp.tgz` của NetBSD).
- `make` mặc định của NetBSD (`/usr/bin/make` — `bmake`).
- Hệ thống tập tin `tmpfs` được gắn tại `/var/shm` (mặc định có sẵn trên NetBSD để hỗ trợ `shm_open(3)` cho POSIX Unnamed Semaphore và Shared Memory).

Kiểm tra nhanh môi trường:
```sh
uname -a
cc --version
mount | grep /var/shm
```

---

## 2. Biên dịch, Kiểm thử & Chạy Demo

```sh
cd /root/sem_ipc_project

# Biên dịch sạch toàn bộ thư viện + 7 chương trình + bộ kiểm thử (0 cảnh báo)
make clean && make all

# Chạy 10 bài kiểm thử tự động
make test

# Kiểm tra bảng System V Semaphore trong nhân (phải trống = 0 rò rỉ)
ipcs -s
```

Chạy từng bài demo theo đúng thứ tự trình bày:
```sh
make demo-race       # Demo 1: Race Condition (không khóa) vs. Mutual Exclusion (3 backend)
make demo-prodcons   # Demo 2: Producer-Consumer + Poison Pill + Sum/XOR
make demo-rw         # Demo 3: Readers-Writers (Reader-Preference vs. Fair Turnstile)
make demo-dining     # Demo 4: Dining Philosophers (Atomic vs. Deadlock) & Wait-For-Zero
make demo-barber     # Demo 5: Sleeping Barber đa tiến trình
make demo-crash      # Demo 6: Bắn SIGKILL (-9) chứng minh System V SEM_UNDO tự hồi khóa
make bench           # Demo 7: Đo hiệu năng 3 backend và xuất CSV
```

---

## 3. Các Điểm Khác biệt Quan trọng của NetBSD so với Linux

1. **Không có `semtimedop(2)` trên NetBSD:**
   - Trong `src/core/sysv_sem.c`, hàm `sysv_semtimedop_portable()` dùng `semop(..., IPC_NOWAIT)` kết hợp `nanosleep()` tăng dần đến `deadline`, giữ trọn tính nguyên tử All-or-Nothing cho cả thao tác gộp nhiều semaphore.
2. **Thư mục Shared Memory là `/var/shm`:**
   - NetBSD lưu các đối tượng `shm_open("/name")` dưới dạng file ẩn `/var/shm/.shmobj_<name>` (thay vì `/dev/shm/<name>` như Linux).
3. **Giới hạn mặc định `SEMMNI = 10`:**
   - Nhân NetBSD mặc định cho phép tối đa **10 mảng System V Semaphore** đồng thời (`sysctl kern.ipc.semmni`).
   - Toàn bộ các chương trình trong dự án đều gọi `semctl(semid, 0, IPC_RMID)` để thu dọn sạch trước khi thoát.
   - Nếu đang demo mà bấm `Ctrl+C` giữa chừng làm sót semaphore, dọn nhanh bằng:
     ```sh
     ipcs -s
     ipcrm -s <SEMID>
     make clean-ipc
     ```
4. **POSIX Semaphore trên NetBSD (`librt` + `_ksem`):**
   - POSIX Named (`sem_open`) và POSIX Unnamed (`sem_init(pshared=1)`) đều được hỗ trợ đầy đủ trên NetBSD 10/11 qua cơ chế `_ksem` của nhân và cần liên kết cờ `-pthread -lrt`.
