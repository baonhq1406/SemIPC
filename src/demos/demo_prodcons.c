/*
 * Demo 2: Multi-Process Producer-Consumer Bounded Ring Buffer with Live TUI
 *
 * Classic 3-Semaphore IPC Pattern:
 *   - empty (counting, init = BUFFER_SIZE): blocks producers when buffer is full
 *   - full  (counting, init = 0):           blocks consumers when buffer is empty
 *   - mutex (binary,   init = 1):           protects ring buffer indices & slots
 *
 * Supports all 4 semaphore backends + strict end-to-end data integrity checks
 * (sum, XOR, per-item checksum, zero lost/duplicated/corrupted items).
 */

#include "common.h"
#include "ipc_sem.h"
#include "tui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_BUF_CAP 16
#define MAX_WORKERS 16
#define LOG_LINES   6

typedef enum {
    ST_STARTING = 0,
    ST_PRODUCING,
    ST_WAIT_EMPTY,
    ST_WAIT_FULL,
    ST_WAIT_MUTEX,
    ST_IN_CS,
    ST_CONSUMING,
    ST_DONE
} worker_state_t;

typedef struct {
    int item_id;      /* -1 = poison pill for clean consumer shutdown */
    int producer_idx;
    uint32_t payload;
    uint32_t checksum;
    int occupied;
} buffer_slot_t;

typedef struct {
    pid_t pid;
    int is_producer;
    int idx;
    atomic_int state;
    atomic_int ops_done;
    atomic_int last_item;
} worker_info_t;

typedef struct {
    int capacity;
    int head;
    int tail;
    int count;
    buffer_slot_t slots[MAX_BUF_CAP];

    uint64_t produced_total;
    uint64_t consumed_total;
    uint64_t sum_produced;
    uint64_t sum_consumed;
    uint64_t xor_produced;
    uint64_t xor_consumed;
    uint64_t checksum_errors;
    uint64_t overflow_errors;
    uint64_t underflow_errors;

    int num_workers;
    worker_info_t workers[MAX_WORKERS];

    int log_head;
    char logs[LOG_LINES][96];
} pc_shm_t;

static volatile sig_atomic_t g_stop = 0;

static uint32_t compute_checksum(int item_id, int prod_idx, uint32_t payload) {
    uint32_t h = 0x9E3779B9U;
    h ^= (uint32_t)item_id * 2654435761U;
    h ^= (uint32_t)(prod_idx + 1) * 2246822519U;
    h ^= payload * 3266489917U;
    return h ^ (h >> 16);
}

static void push_log(pc_shm_t *shm, const char *msg) {
    int pos = shm->log_head % LOG_LINES;
    snprintf(shm->logs[pos], sizeof(shm->logs[pos]), "%s", msg);
    shm->log_head++;
}

static const char *state_label(worker_state_t st) {
    switch (st) {
        case ST_STARTING:   return ANSI_DIM     "START     " ANSI_RESET;
        case ST_PRODUCING:  return ANSI_CYAN    "PRODUCING " ANSI_RESET;
        case ST_WAIT_EMPTY: return ANSI_BYELLOW "WAIT_EMPTY" ANSI_RESET;
        case ST_WAIT_FULL:  return ANSI_BYELLOW "WAIT_FULL " ANSI_RESET;
        case ST_WAIT_MUTEX: return ANSI_MAGENTA "WAIT_MUTEX" ANSI_RESET;
        case ST_IN_CS:      return ANSI_BGREEN  "IN_CS     " ANSI_RESET;
        case ST_CONSUMING:  return ANSI_BLUE    "CONSUMING " ANSI_RESET;
        case ST_DONE:       return ANSI_GREEN   "DONE      " ANSI_RESET;
        default:            return "UNKNOWN   ";
    }
}

static void render_dashboard(tui_frame_t *f, pc_shm_t *shm, ipc_backend_t backend,
                             ipc_sem_t *sem_empty, ipc_sem_t *sem_full, ipc_sem_t *sem_mutex,
                             int total_target, uint64_t start_ms) {
    int v_empty = 0, v_full = 0, v_mutex = 0;
    ipc_sem_getvalue(sem_empty, &v_empty);
    ipc_sem_getvalue(sem_full, &v_full);
    ipc_sem_getvalue(sem_mutex, &v_mutex);

    tui_frame_reset(f);
    char sub[128];
    snprintf(sub, sizeof(sub), "Backend: %s | Elapsed: %.1fs | Press Ctrl+C to stop",
             ipc_backend_name(backend), (double)(ipc_now_ms() - start_ms) / 1000.0);
    tui_append_banner(f, "DEMO 2: MULTI-PROCESS PRODUCER-CONSUMER RING BUFFER (IPC)", sub, 86);

    tui_frame_printf(f, "\n" ANSI_BWHITE " [1] Live Semaphore Counters" ANSI_RESET "\n");
    tui_frame_printf(f, "   EMPTY (free slots):  %2d/%-2d ", v_empty, shm->capacity);
    tui_append_bar(f, v_empty, shm->capacity, 18, ANSI_CYAN);
    tui_frame_printf(f, "   FULL (ready items): %2d/%-2d ", v_full, shm->capacity);
    tui_append_bar(f, v_full, shm->capacity, 18, ANSI_GREEN);
    tui_frame_printf(f, "\n   MUTEX (CS lock):     %2d/1  ", v_mutex);
    tui_frame_printf(f, "%s   Progress: %llu/%d items\n",
                     v_mutex > 0 ? ANSI_GREEN "[UNLOCKED]" ANSI_RESET : ANSI_BRED "[LOCKED]  " ANSI_RESET,
                     (unsigned long long)shm->consumed_total, total_target);

    if (backend == IPC_BACKEND_CUSTOM_FUTEX) {
        futex_sem_stats_t sm;
        if (ipc_sem_get_futex_stats(sem_mutex, &sm) == 0) {
            tui_frame_printf(f, ANSI_DIM "   Custom Futex MUTEX stats: fast=%llu | slow(FUTEX_WAIT)=%llu | wakes=%llu\n" ANSI_RESET,
                             (unsigned long long)sm.fast_acquires,
                             (unsigned long long)sm.slow_acquires,
                             (unsigned long long)sm.wakeups);
        }
    }

    tui_append_rule(f, 86);
    tui_frame_printf(f, ANSI_BWHITE " [2] Shared Memory Circular Buffer" ANSI_RESET
                     "  (TAIL/write=%d, HEAD/read=%d, occupancy=%d/%d)\n   ",
                     shm->tail, shm->head, shm->count, shm->capacity);

    for (int i = 0; i < shm->capacity; i++) {
        buffer_slot_t sl = shm->slots[i];
        char ptr_tag[4] = " ";
        if (i == shm->head && i == shm->tail) strcpy(ptr_tag, "*");
        else if (i == shm->head) strcpy(ptr_tag, "R");
        else if (i == shm->tail) strcpy(ptr_tag, "W");

        if (sl.occupied) {
            if (sl.item_id < 0) {
                tui_frame_printf(f, ANSI_BMAG "[%s:END]" ANSI_RESET " ", ptr_tag);
            } else {
                tui_frame_printf(f, ANSI_BGREEN "[%s:%03d]" ANSI_RESET " ", ptr_tag, sl.item_id % 1000);
            }
        } else {
            tui_frame_printf(f, ANSI_DIM "[%s:---]" ANSI_RESET " ", ptr_tag);
        }
        if ((i + 1) % 8 == 0 && i + 1 < shm->capacity) {
            tui_frame_printf(f, "\n   ");
        }
    }
    tui_frame_printf(f, "\n" ANSI_DIM "   Legend: R=Read(head), W=Write(tail), *=Both, ###=Item ID\n" ANSI_RESET);

    tui_append_rule(f, 86);
    tui_frame_printf(f, ANSI_BWHITE " [3] Worker Processes (Live State)" ANSI_RESET "\n");
    for (int i = 0; i < shm->num_workers; i++) {
        worker_info_t *w = &shm->workers[i];
        worker_state_t st = (worker_state_t)atomic_load(&w->state);
        tui_frame_printf(f, "   %s-%d (PID %-6d) | State: %s | Ops: %-4d | Last Item: #%d\n",
                         w->is_producer ? ANSI_CYAN "PRODUCER" ANSI_RESET : ANSI_BLUE "CONSUMER" ANSI_RESET,
                         w->idx + 1, (int)w->pid,
                         state_label(st),
                         atomic_load(&w->ops_done),
                         atomic_load(&w->last_item));
    }

    tui_append_rule(f, 86);
    tui_frame_printf(f, ANSI_BWHITE " [4] Recent Critical Section Activity" ANSI_RESET "\n");
    int total_logs = shm->log_head;
    int start_idx = total_logs > LOG_LINES ? total_logs - LOG_LINES : 0;
    for (int i = start_idx; i < total_logs; i++) {
        tui_frame_printf(f, "   > %s\n", shm->logs[i % LOG_LINES]);
    }

    tui_frame_flush(f, true);
}

static void run_producer(pc_shm_t *shm, int worker_slot, int prod_idx, int items_to_make,
                         ipc_backend_t backend, const char *s_empty, const char *s_full,
                         const char *s_mutex, int base_delay_ms) {
    ipc_sem_t *empty = ipc_sem_open_existing(backend, s_empty);
    ipc_sem_t *full  = ipc_sem_open_existing(backend, s_full);
    ipc_sem_t *mutex = ipc_sem_open_existing(backend, s_mutex);
    if (!empty || !full || !mutex) _exit(2);

    worker_info_t *me = &shm->workers[worker_slot];
    uint32_t rng = (uint32_t)(getpid() * 7919U + (uint32_t)prod_idx * 101U);

    for (int k = 1; k <= items_to_make && !g_stop; k++) {
        atomic_store(&me->state, ST_PRODUCING);
        if (base_delay_ms > 0) {
            ipc_sleep_ms((uint64_t)(base_delay_ms / 2 + (int)(ipc_rand_next(&rng) % (uint32_t)base_delay_ms)));
        }

        int item_id = prod_idx * 10000 + k;
        uint32_t payload = ipc_rand_next(&rng);
        uint32_t csum = compute_checksum(item_id, prod_idx, payload);

        atomic_store(&me->state, ST_WAIT_EMPTY);
        while (ipc_sem_wait(empty) == -1) {
            if (errno == EINTR && !g_stop) continue;
            goto done;
        }

        atomic_store(&me->state, ST_WAIT_MUTEX);
        while (ipc_sem_wait(mutex) == -1) {
            if (errno == EINTR && !g_stop) continue;
            ipc_sem_post(empty);
            goto done;
        }

        atomic_store(&me->state, ST_IN_CS);
        if (shm->count >= shm->capacity) {
            shm->overflow_errors++;
        } else {
            int pos = shm->tail;
            shm->slots[pos].item_id = item_id;
            shm->slots[pos].producer_idx = prod_idx;
            shm->slots[pos].payload = payload;
            shm->slots[pos].checksum = csum;
            shm->slots[pos].occupied = 1;
            shm->tail = (shm->tail + 1) % shm->capacity;
            shm->count++;

            shm->produced_total++;
            shm->sum_produced += (uint64_t)payload;
            shm->xor_produced ^= ((uint64_t)item_id << 32) | (uint64_t)payload;

            char msg[96];
            snprintf(msg, sizeof(msg), "[PID %d] Producer-%d -> PUT item #%d into slot[%d] (buf=%d/%d)",
                     (int)getpid(), prod_idx + 1, item_id, pos, shm->count, shm->capacity);
            push_log(shm, msg);
        }
        if (base_delay_ms > 0) ipc_sleep_ms(12);

        ipc_sem_post(mutex);
        ipc_sem_post(full);

        atomic_fetch_add(&me->ops_done, 1);
        atomic_store(&me->last_item, item_id);
    }

done:
    atomic_store(&me->state, ST_DONE);
    ipc_sem_close(empty);
    ipc_sem_close(full);
    ipc_sem_close(mutex);
    _exit(0);
}

static void run_consumer(pc_shm_t *shm, int worker_slot, int cons_idx,
                         ipc_backend_t backend, const char *s_empty, const char *s_full,
                         const char *s_mutex, int base_delay_ms) {
    ipc_sem_t *empty = ipc_sem_open_existing(backend, s_empty);
    ipc_sem_t *full  = ipc_sem_open_existing(backend, s_full);
    ipc_sem_t *mutex = ipc_sem_open_existing(backend, s_mutex);
    if (!empty || !full || !mutex) _exit(2);

    worker_info_t *me = &shm->workers[worker_slot];
    uint32_t rng = (uint32_t)(getpid() * 65537U + (uint32_t)cons_idx * 37U);

    while (!g_stop) {
        atomic_store(&me->state, ST_WAIT_FULL);
        while (ipc_sem_wait(full) == -1) {
            if (errno == EINTR && !g_stop) continue;
            goto done;
        }

        atomic_store(&me->state, ST_WAIT_MUTEX);
        while (ipc_sem_wait(mutex) == -1) {
            if (errno == EINTR && !g_stop) continue;
            ipc_sem_post(full);
            goto done;
        }

        atomic_store(&me->state, ST_IN_CS);
        buffer_slot_t taken = {0};
        int pos = shm->head;
        if (shm->count <= 0) {
            shm->underflow_errors++;
        } else {
            taken = shm->slots[pos];
            shm->slots[pos].occupied = 0;
            shm->slots[pos].item_id = 0;
            shm->head = (shm->head + 1) % shm->capacity;
            shm->count--;

            if (taken.item_id >= 0) {
                uint32_t expected_cs = compute_checksum(taken.item_id, taken.producer_idx, taken.payload);
                if (expected_cs != taken.checksum) {
                    shm->checksum_errors++;
                }
                shm->consumed_total++;
                shm->sum_consumed += (uint64_t)taken.payload;
                shm->xor_consumed ^= ((uint64_t)taken.item_id << 32) | (uint64_t)taken.payload;

                char msg[96];
                snprintf(msg, sizeof(msg), "[PID %d] Consumer-%d <- GET item #%d from slot[%d] (buf=%d/%d)",
                         (int)getpid(), cons_idx + 1, taken.item_id, pos, shm->count, shm->capacity);
                push_log(shm, msg);
            }
        }
        if (base_delay_ms > 0) ipc_sleep_ms(12);

        ipc_sem_post(mutex);
        ipc_sem_post(empty);

        if (taken.item_id < 0) {
            /* Poison pill received -> graceful shutdown */
            break;
        }

        atomic_fetch_add(&me->ops_done, 1);
        atomic_store(&me->last_item, taken.item_id);

        atomic_store(&me->state, ST_CONSUMING);
        if (base_delay_ms > 0) {
            ipc_sleep_ms((uint64_t)(base_delay_ms / 2 + (int)(ipc_rand_next(&rng) % (uint32_t)(base_delay_ms + 40))));
        }
    }

done:
    atomic_store(&me->state, ST_DONE);
    ipc_sem_close(empty);
    ipc_sem_close(full);
    ipc_sem_close(mutex);
    _exit(0);
}

static void usage(const char *prog) {
    printf("Usage: %s [--producers P] [--consumers C] [--bufsize B] [--items N]\n"
           "          [--backend sysv|posix-named|posix-unnamed|futex]\n"
           "          [--speed fast|normal|slow] [--plain]\n", prog);
}

int main(int argc, char **argv) {
    int n_prod = 2;
    int n_cons = 2;
    int bufsize = 8;
    int items_per_prod = 15;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;
    int base_delay_ms = 140;
    bool plain = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--producers") == 0 && i + 1 < argc) n_prod = atoi(argv[++i]);
        else if (strcmp(argv[i], "--consumers") == 0 && i + 1 < argc) n_cons = atoi(argv[++i]);
        else if (strcmp(argv[i], "--bufsize") == 0 && i + 1 < argc) bufsize = atoi(argv[++i]);
        else if (strcmp(argv[i], "--items") == 0 && i + 1 < argc) items_per_prod = atoi(argv[++i]);
        else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) {
                fprintf(stderr, "Invalid backend.\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            const char *sp = argv[++i];
            if (strcmp(sp, "fast") == 0) base_delay_ms = 0;
            else if (strcmp(sp, "normal") == 0) base_delay_ms = 140;
            else if (strcmp(sp, "slow") == 0) base_delay_ms = 320;
        } else if (strcmp(argv[i], "--plain") == 0) {
            plain = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
    }

    if (n_prod < 1) n_prod = 1;
    if (n_cons < 1) n_cons = 1;
    if (n_prod + n_cons > MAX_WORKERS) { n_prod = 4; n_cons = 4; }
    if (bufsize < 2) bufsize = 2;
    if (bufsize > MAX_BUF_CAP) bufsize = MAX_BUF_CAP;
    if (items_per_prod < 1) items_per_prod = 1;
    if (!tui_is_tty()) plain = true;

    ipc_install_stop_handler(&g_stop);

    pid_t mypid = getpid();
    char shm_name[64], s_empty[64], s_full[64], s_mutex[64];
    snprintf(shm_name, sizeof(shm_name), "pc_shm_%d", (int)mypid);
    snprintf(s_empty, sizeof(s_empty), "pc_empty_%d", (int)mypid);
    snprintf(s_full,  sizeof(s_full),  "pc_full_%d",  (int)mypid);
    snprintf(s_mutex, sizeof(s_mutex), "pc_mutex_%d", (int)mypid);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_name, sizeof(pc_shm_t)) != 0) {
        perror("ipc_shm_create");
        return 1;
    }
    pc_shm_t *shm = (pc_shm_t *)shm_obj.addr;
    shm->capacity = bufsize;
    shm->num_workers = n_prod + n_cons;

    ipc_sem_t *sem_empty = ipc_sem_create(backend, s_empty, (unsigned int)bufsize);
    ipc_sem_t *sem_full  = ipc_sem_create(backend, s_full,  0);
    ipc_sem_t *sem_mutex = ipc_sem_create(backend, s_mutex, 1);
    if (!sem_empty || !sem_full || !sem_mutex) {
        perror("ipc_sem_create");
        ipc_sem_destroy(sem_empty);
        ipc_sem_destroy(sem_full);
        ipc_sem_destroy(sem_mutex);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    pid_t prod_pids[MAX_WORKERS] = {0};
    pid_t cons_pids[MAX_WORKERS] = {0};
    int slot = 0;

    for (int p = 0; p < n_prod; p++) {
        shm->workers[slot].is_producer = 1;
        shm->workers[slot].idx = p;
        atomic_init(&shm->workers[slot].state, ST_STARTING);
        pid_t pid = fork();
        if (pid == 0) {
            run_producer(shm, slot, p, items_per_prod, backend, s_empty, s_full, s_mutex, base_delay_ms);
        }
        shm->workers[slot].pid = pid;
        prod_pids[p] = pid;
        slot++;
    }

    for (int c = 0; c < n_cons; c++) {
        shm->workers[slot].is_producer = 0;
        shm->workers[slot].idx = c;
        atomic_init(&shm->workers[slot].state, ST_STARTING);
        pid_t pid = fork();
        if (pid == 0) {
            run_consumer(shm, slot, c, backend, s_empty, s_full, s_mutex, base_delay_ms);
        }
        shm->workers[slot].pid = pid;
        cons_pids[c] = pid;
        slot++;
    }

    tui_frame_t frame;
    tui_frame_init(&frame, 16384);
    if (!plain) tui_enter_live();

    uint64_t t0 = ipc_now_ms();
    int total_target = n_prod * items_per_prod;
    int alive_prod = n_prod;
    int alive_cons = n_cons;
    bool pills_sent = false;

    while ((alive_prod > 0 || alive_cons > 0) && !g_stop) {
        for (int p = 0; p < n_prod; p++) {
            if (prod_pids[p] > 0 && waitpid(prod_pids[p], NULL, WNOHANG) > 0) {
                prod_pids[p] = 0;
                alive_prod--;
            }
        }
        if (alive_prod == 0 && !pills_sent) {
            /* All producers finished -> inject poison pills for each consumer */
            for (int c = 0; c < n_cons && !g_stop; c++) {
                while (ipc_sem_wait(sem_empty) == -1 && errno == EINTR && !g_stop) {}
                if (g_stop) break;
                while (ipc_sem_wait(sem_mutex) == -1 && errno == EINTR && !g_stop) {}
                if (g_stop) { ipc_sem_post(sem_empty); break; }

                int pos = shm->tail;
                shm->slots[pos].item_id = -1;
                shm->slots[pos].occupied = 1;
                shm->tail = (shm->tail + 1) % shm->capacity;
                shm->count++;

                ipc_sem_post(sem_mutex);
                ipc_sem_post(sem_full);
            }
            pills_sent = true;
        }
        for (int c = 0; c < n_cons; c++) {
            if (cons_pids[c] > 0 && waitpid(cons_pids[c], NULL, WNOHANG) > 0) {
                cons_pids[c] = 0;
                alive_cons--;
            }
        }

        if (!plain) {
            render_dashboard(&frame, shm, backend, sem_empty, sem_full, sem_mutex, total_target, t0);
            ipc_sleep_ms(60);
        } else {
            ipc_sleep_ms(5);
        }
    }

    if (g_stop) {
        for (int p = 0; p < n_prod; p++) if (prod_pids[p] > 0) kill(prod_pids[p], SIGTERM);
        for (int c = 0; c < n_cons; c++) if (cons_pids[c] > 0) kill(cons_pids[c], SIGTERM);
    }
    for (int p = 0; p < n_prod; p++) if (prod_pids[p] > 0) waitpid(prod_pids[p], NULL, 0);
    for (int c = 0; c < n_cons; c++) if (cons_pids[c] > 0) waitpid(cons_pids[c], NULL, 0);

    if (!plain) {
        render_dashboard(&frame, shm, backend, sem_empty, sem_full, sem_mutex, total_target, t0);
        tui_exit_live();
    }

    uint64_t elapsed_ms = ipc_now_ms() - t0;
    bool integrity_ok = !g_stop &&
                        (shm->produced_total == (uint64_t)total_target) &&
                        (shm->consumed_total == (uint64_t)total_target) &&
                        (shm->sum_produced == shm->sum_consumed) &&
                        (shm->xor_produced == shm->xor_consumed) &&
                        (shm->checksum_errors == 0) &&
                        (shm->overflow_errors == 0) &&
                        (shm->underflow_errors == 0) &&
                        (shm->count == 0);

    printf("\n" ANSI_BOLD "=== PRODUCER-CONSUMER INTEGRITY SUMMARY ===" ANSI_RESET "\n");
    printf("  Backend         : %s\n", ipc_backend_name(backend));
    printf("  Config          : %d Producers x %d items, %d Consumers, Buffer=%d\n",
           n_prod, items_per_prod, n_cons, bufsize);
    printf("  Elapsed Time    : %.2f s\n", (double)elapsed_ms / 1000.0);
    printf("  Items Produced  : %llu / %d\n", (unsigned long long)shm->produced_total, total_target);
    printf("  Items Consumed  : %llu / %d\n", (unsigned long long)shm->consumed_total, total_target);
    printf("  Payload Sum Eq  : %s (prod=%llu, cons=%llu)\n",
           shm->sum_produced == shm->sum_consumed ? ANSI_GREEN "MATCH" ANSI_RESET : ANSI_BRED "MISMATCH" ANSI_RESET,
           (unsigned long long)shm->sum_produced, (unsigned long long)shm->sum_consumed);
    printf("  Payload XOR Eq  : %s (0x%016llx vs 0x%016llx)\n",
           shm->xor_produced == shm->xor_consumed ? ANSI_GREEN "MATCH" ANSI_RESET : ANSI_BRED "MISMATCH" ANSI_RESET,
           (unsigned long long)shm->xor_produced, (unsigned long long)shm->xor_consumed);
    printf("  Errors          : checksum=%llu, overflow=%llu, underflow=%llu\n",
           (unsigned long long)shm->checksum_errors,
           (unsigned long long)shm->overflow_errors,
           (unsigned long long)shm->underflow_errors);
    printf("  Overall Result  : %s\n\n",
           integrity_ok ? ANSI_BGREEN "PASS (0 lost, 0 duplicated, 0 corrupted)" ANSI_RESET
                        : (g_stop ? ANSI_YELLOW "STOPPED BY USER" ANSI_RESET : ANSI_BRED "FAIL" ANSI_RESET));

    tui_frame_free(&frame);
    ipc_sem_destroy(sem_empty);
    ipc_sem_destroy(sem_full);
    ipc_sem_destroy(sem_mutex);
    ipc_shm_destroy(&shm_obj);

    return (integrity_ok || g_stop) ? 0 : 1;
}
