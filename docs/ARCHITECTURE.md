# System Architecture — Semaphores in IPC (v2.0 Capstone)

## 1. Layered System Architecture

```mermaid
flowchart TD
    subgraph UI["Presentation & Control Layer (Member 3)"]
        WEB["sem_webd (Pure-C HTTP/1.1 Server)<br/>+ web/index.html Offline Dashboard"]
        STUDIO["sem_ipc_studio (Interactive TUI Menu)"]
        INSPECT["sem_inspect (Kernel SEM_INFO + /dev/shm)"]
    end

    subgraph APPS["Real-World Applications & Classic Demos (Member 2 & 4)"]
        JOBD["sem_jobd + sem_jobctl<br/>Self-Healing Multi-Process Job Cluster"]
        POOL["sem_pool<br/>Unrelated-Process Resource Pool"]
        DEMOS["8 Classic & Kernel Demos<br/>Race, ProdCons, RW, SysV Atomic, SEM_UNDO, Barber, Bench"]
        TESTS["16-Test Verification, Stress & ASan Suite"]
    end

    subgraph PRIM["Reusable High-Level IPC Primitives & Observability (Member 1)"]
        BAR["ipc_barrier_t<br/>2-Phase Turnstile Barrier"]
        RWL["ipc_rwlock_t<br/>Fair Starvation-Free RWLock"]
        RB["ipc_ringbuf_t<br/>Bounded SHM Message Channel"]
        TR["ipc_trace_t<br/>Lock-Free Nanosecond Event Tracer"]
    end

    subgraph CORE["Polymorphic IPC Semaphore Engine — libsemipc.a (Member 1)"]
        POLY["ipc_sem_t Unified Abstraction + ipc_shm_t"]
        SYSV["System V Backend<br/>semget / semop / semtimedop / semctl / SEM_UNDO"]
        PN["POSIX Named Backend<br/>sem_open / /dev/shm/sem.*"]
        PU["POSIX Unnamed Backend<br/>sem_init(pshared=1) + mmap"]
        FTX["Custom Futex Backend<br/>64-bit Atomic CAS + SYS_futex"]
    end

    WEB --> JOBD
    WEB --> DEMOS
    WEB --> INSPECT
    STUDIO --> DEMOS
    STUDIO --> JOBD
    STUDIO --> POOL
    JOBD --> RB
    JOBD --> RWL
    JOBD --> TR
    JOBD --> SYSV
    DEMOS --> POLY
    DEMOS --> TR
    TESTS --> PRIM
    TESTS --> POLY
    BAR --> POLY
    RWL --> POLY
    RB --> POLY
    POLY --> SYSV
    POLY --> PN
    POLY --> PU
    POLY --> FTX
```

---

## 2. Custom Futex IPC Semaphore: 64-Bit Atomic State Machine (`src/core/futex_sem.c`)

Packing `nwaiters` (upper 32 bits) and `value` (lower 32 bits) into a **single 64-bit cache-line-aligned atomic word** guarantees a single total modification order, eliminating lost-wakeup races without a mutex:

```text
 63                              32 31                               0
┌──────────────────────────────────┬──────────────────────────────────┐
│      nwaiters (uint32_t)         │        value (uint32_t)          │
│   Processes sleeping in kernel   │   Available tokens (futex word)  │
└──────────────────────────────────┴──────────────────────────────────┘
                                    ▲
                                    └─ Passed to syscall(SYS_futex, &val_word, FUTEX_WAIT, 0, ...)
                                       (Non-private FUTEX_WAIT hashes by shared physical page!)
```

### Acquire (`futex_sem_wait`) vs. Release (`futex_sem_post`) Flow

```mermaid
flowchart LR
    W1["wait(): Load 64-bit state"] --> W2{"value > 0?"}
    W2 -- "Yes (Fast Path)" --> W3["CAS: state -> state - 1<br/>(0 kernel syscalls!)"]
    W3 --> DONE["Acquired"]
    W2 -- "No (Slow Path)" --> W4["CAS: waiters += 1<br/>(only if value == 0)"]
    W4 --> W5["SYS_futex(FUTEX_WAIT, expected=0)<br/>Kernel parks process"]
    W5 --> W6{"Woken & value > 0?"}
    W6 -- "Yes" --> W7["CAS: value -= 1 AND waiters -= 1<br/>in 1 atomic instruction"]
    W7 --> DONE
    W6 -- "No (spurious / stolen)" --> W5
```

---

## 3. Self-Healing IPC Job Cluster (`sem_jobd` + `sem_jobctl`)

Demonstrates how **all IPC primitives cooperate in production Linux systems**:

```mermaid
sequenceDiagram
    participant Client as sem_jobctl (Unrelated Process)
    participant Queue as ipc_ringbuf_t (3 Semaphores)
    participant Worker as Worker-i Process
    participant Kernel as Linux Kernel (SysV SEM_UNDO)
    participant Master as sem_jobd Supervisor

    Client->>Queue: ipc_ringbuf_push(job, attempt=1)
    Worker->>Queue: ipc_ringbuf_pop(&job)
    Worker->>Kernel: semop(lease[i], -1, SEM_UNDO) [val: 1 -> 0]
    Note over Worker: Crash / SIGKILL (-9) mid-job!
    Worker--xKernel: Process killed immediately
    Kernel->>Kernel: exit_sem() applies semadj=+1 [lease[i]: 0 -> 1]
    Master->>Master: waitpid(WNOHANG) detects WIFSIGNALED
    Master->>Kernel: semctl(GETVAL) confirms lease[i] == 1
    Master->>Queue: Re-enqueue job (attempt=2)
    Master->>Worker: fork() replacement Worker-i
    Worker->>Queue: Pops job (attempt=2) & completes cleanly!
```
