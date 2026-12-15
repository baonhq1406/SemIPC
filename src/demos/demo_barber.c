/*
 * Demo 8: Multi-Process Sleeping Barber Problem (Live TUI + Event Tracing)
 *
 * Completes the 4 Classic OS Synchronization Problems alongside Producer-Consumer,
 * Readers-Writers, and Dining Philosophers.
 *
 * 3-Semaphore IPC Protocol:
 *   - customers (counting, init = 0): wakes sleeping barber when customers arrive
 *   - barbers   (counting, init = 0): signals waiting customer that barber chair is ready
 *   - mutex     (binary,   init = 1): guards shared waiting-room chairs & count
 */

#include "common.h"
#include "ipc_sem.h"
#include "ipc_trace.h"
#include "tui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_CHAIRS 12
#define BARBER_LOG_LINES 6

typedef enum {
    BARBER_SLEEPING = 0,
    BARBER_CUTTING,
    BARBER_CLOSED
} barber_state_t;

typedef struct {
    int num_chairs;
    int waiting;
    int head;
    int tail;
    int chairs[MAX_CHAIRS]; /* 0 = empty, >0 = customer ID */

    atomic_int barber_state;
    pid_t barber_pid;
    int current_customer;
    int shop_closing;

    int served_count;
    int balked_count;
    int invariant_violations;

    int log_seq;
    char logs[BARBER_LOG_LINES][96];
} barber_shm_t;

static volatile sig_atomic_t g_stop = 0;

static void barber_log(barber_shm_t *shm, const char *msg) {
    snprintf(shm->logs[shm->log_seq % BARBER_LOG_LINES], 96, "%s", msg);
    shm->log_seq++;
}

static void render_barber_tui(tui_frame_t *f, barber_shm_t *shm, ipc_backend_t backend,
                              ipc_sem_t *sem_cust, ipc_sem_t *sem_barb,
                              int total_customers, uint64_t start_ms) {
    int vc = 0, vb = 0;
    ipc_sem_getvalue(sem_cust, &vc);
    ipc_sem_getvalue(sem_barb, &vb);

    tui_frame_reset(f);
    char sub[128];
    snprintf(sub, sizeof(sub), "Backend: %s | Chairs: %d | Elapsed: %.1fs",
             ipc_backend_short_name(backend), shm->num_chairs,
             (double)(ipc_now_ms() - start_ms) / 1000.0);
    tui_append_banner(f, "DEMO 8: MULTI-PROCESS SLEEPING BARBER PROBLEM (IPC SEMAPHORES)", sub, 86);

    barber_state_t bst = (barber_state_t)atomic_load(&shm->barber_state);
    tui_frame_printf(f, "\n" ANSI_BWHITE " [1] Barber Chair (PID %d)" ANSI_RESET "\n", (int)shm->barber_pid);
    if (bst == BARBER_CUTTING) {
        tui_frame_printf(f, "   Status: " ANSI_BGREEN "✂ CUTTING HAIR" ANSI_RESET
                         "  --> Serving Customer #%02d\n", shm->current_customer);
    } else if (bst == BARBER_SLEEPING) {
        tui_frame_printf(f, "   Status: " ANSI_BYELLOW "Zzz SLEEPING  " ANSI_RESET
                         "  --> Blocked on sem_wait(customers)\n");
    } else {
        tui_frame_printf(f, "   Status: " ANSI_CYAN "SHOP CLOSED   " ANSI_RESET "\n");
    }
    tui_frame_printf(f, "   Semaphores: customers=%d | barbers=%d | waiting=%d/%d\n",
                     vc, vb, shm->waiting, shm->num_chairs);

    tui_append_rule(f, 86);
    tui_frame_printf(f, ANSI_BWHITE " [2] Waiting Room Chairs (%d/%d occupied)" ANSI_RESET "\n   ",
                     shm->waiting, shm->num_chairs);
    for (int i = 0; i < shm->num_chairs; i++) {
        if (shm->chairs[i] > 0) {
            tui_frame_printf(f, ANSI_BCYAN "[C%d: #%02d] " ANSI_RESET, i, shm->chairs[i]);
        } else {
            tui_frame_printf(f, ANSI_DIM "[C%d: ---] " ANSI_RESET, i);
        }
        if ((i + 1) % 6 == 0 && i + 1 < shm->num_chairs) tui_frame_printf(f, "\n   ");
    }
    tui_frame_printf(f, "\n\n   Progress: Served=%s%d" ANSI_RESET " | Balked(Full)=%s%d" ANSI_RESET
                     " | Total=%d/%d | Violations=%d\n",
                     ANSI_BGREEN, shm->served_count,
                     ANSI_BYELLOW, shm->balked_count,
                     shm->served_count + shm->balked_count, total_customers,
                     shm->invariant_violations);

    tui_append_rule(f, 86);
    tui_frame_printf(f, ANSI_BWHITE " [3] Recent Shop Events" ANSI_RESET "\n");
    int st = shm->log_seq > BARBER_LOG_LINES ? shm->log_seq - BARBER_LOG_LINES : 0;
    for (int i = st; i < shm->log_seq; i++) {
        tui_frame_printf(f, "   > %s\n", shm->logs[i % BARBER_LOG_LINES]);
    }
    tui_frame_flush(f, true);
}

static void run_barber_proc(barber_shm_t *shm, ipc_backend_t backend,
                            const char *n_cust, const char *n_barb, const char *n_mtx,
                            const char *trace_name, int cut_ms) {
    ipc_sem_t *sem_cust = ipc_sem_open_existing(backend, n_cust);
    ipc_sem_t *sem_barb = ipc_sem_open_existing(backend, n_barb);
    ipc_sem_t *sem_mtx  = ipc_sem_open_existing(backend, n_mtx);
    ipc_trace_t tr;
    bool has_tr = (trace_name && ipc_trace_open(&tr, trace_name) == 0);
    if (!sem_cust || !sem_barb || !sem_mtx) _exit(2);

    while (!g_stop) {
        atomic_store(&shm->barber_state, BARBER_SLEEPING);
        if (has_tr) ipc_trace_record(&tr, TRACE_WAIT_ENTER, 0, "Barber", "customers", 0);

        while (ipc_sem_wait(sem_cust) == -1) {
            if (errno == EINTR && !g_stop) continue;
            goto close_shop;
        }
        if (has_tr) ipc_trace_record(&tr, TRACE_WAIT_ACQUIRED, 0, "Barber", "customers", 0);

        while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
        if (shm->shop_closing && shm->waiting == 0) {
            ipc_sem_post(sem_mtx);
            break;
        }
        if (shm->waiting <= 0) {
            shm->invariant_violations++;
            ipc_sem_post(sem_mtx);
            continue;
        }

        int cid = shm->chairs[shm->head];
        shm->chairs[shm->head] = 0;
        shm->head = (shm->head + 1) % shm->num_chairs;
        shm->waiting--;
        shm->current_customer = cid;

        char msg[96];
        snprintf(msg, sizeof(msg), "[Barber PID %d] Called Customer #%02d to chair (waiting=%d)",
                 (int)getpid(), cid, shm->waiting);
        barber_log(shm, msg);

        ipc_sem_post(sem_barb);
        ipc_sem_post(sem_mtx);

        atomic_store(&shm->barber_state, BARBER_CUTTING);
        if (has_tr) ipc_trace_record(&tr, TRACE_CS_ENTER, 0, "Barber", "chair", cid);
        if (cut_ms > 0) ipc_sleep_ms((uint64_t)cut_ms);
        if (has_tr) ipc_trace_record(&tr, TRACE_CS_EXIT, 0, "Barber", "chair", cid);

        while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
        shm->served_count++;
        shm->current_customer = 0;
        snprintf(msg, sizeof(msg), "[Barber PID %d] Finished haircut for Customer #%02d (served=%d)",
                 (int)getpid(), cid, shm->served_count);
        barber_log(shm, msg);
        ipc_sem_post(sem_mtx);
    }

close_shop:
    atomic_store(&shm->barber_state, BARBER_CLOSED);
    if (has_tr) ipc_trace_close(&tr);
    ipc_sem_close(sem_cust);
    ipc_sem_close(sem_barb);
    ipc_sem_close(sem_mtx);
    _exit(0);
}

static void run_customer_proc(barber_shm_t *shm, int cid, ipc_backend_t backend,
                              const char *n_cust, const char *n_barb, const char *n_mtx,
                              const char *trace_name) {
    ipc_sem_t *sem_cust = ipc_sem_open_existing(backend, n_cust);
    ipc_sem_t *sem_barb = ipc_sem_open_existing(backend, n_barb);
    ipc_sem_t *sem_mtx  = ipc_sem_open_existing(backend, n_mtx);
    ipc_trace_t tr;
    bool has_tr = (trace_name && ipc_trace_open(&tr, trace_name) == 0);
    if (!sem_cust || !sem_barb || !sem_mtx) _exit(2);

    char role[16];
    snprintf(role, sizeof(role), "Cust-%02d", cid);

    while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
    if (shm->waiting < shm->num_chairs) {
        shm->chairs[shm->tail] = cid;
        shm->tail = (shm->tail + 1) % shm->num_chairs;
        shm->waiting++;
        if (shm->waiting > shm->num_chairs) shm->invariant_violations++;

        char msg[96];
        snprintf(msg, sizeof(msg), "[Cust #%02d PID %d] Sat in waiting room (waiting=%d/%d)",
                 cid, (int)getpid(), shm->waiting, shm->num_chairs);
        barber_log(shm, msg);

        if (has_tr) ipc_trace_record(&tr, TRACE_POST, (uint16_t)cid, role, "customers", shm->waiting);
        ipc_sem_post(sem_cust);
        ipc_sem_post(sem_mtx);

        if (has_tr) ipc_trace_record(&tr, TRACE_WAIT_ENTER, (uint16_t)cid, role, "barbers", 0);
        while (ipc_sem_wait(sem_barb) == -1 && errno == EINTR && !g_stop) {}
        if (has_tr) ipc_trace_record(&tr, TRACE_WAIT_ACQUIRED, (uint16_t)cid, role, "barbers", 0);
    } else {
        shm->balked_count++;
        char msg[96];
        snprintf(msg, sizeof(msg), "[Cust #%02d PID %d] Waiting room FULL (%d/%d) -> left shop!",
                 cid, (int)getpid(), shm->waiting, shm->num_chairs);
        barber_log(shm, msg);
        ipc_sem_post(sem_mtx);
    }

    if (has_tr) ipc_trace_close(&tr);
    ipc_sem_close(sem_cust);
    ipc_sem_close(sem_barb);
    ipc_sem_close(sem_mtx);
    _exit(0);
}

int main(int argc, char **argv) {
    int num_chairs = 3;
    int total_customers = 12;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;
    int cut_ms = 240;
    int arrival_ms = 110;
    bool plain = false;
    const char *trace_out = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--chairs") == 0 && i + 1 < argc) num_chairs = atoi(argv[++i]);
        else if (strcmp(argv[i], "--customers") == 0 && i + 1 < argc) total_customers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) return 1;
        } else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            if (strcmp(argv[++i], "fast") == 0) { cut_ms = 12; arrival_ms = 5; }
        } else if (strcmp(argv[i], "--plain") == 0) plain = true;
        else if (strcmp(argv[i], "--trace-out") == 0 && i + 1 < argc) trace_out = argv[++i];
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--chairs K] [--customers N] [--backend ...] [--speed fast|normal] [--plain] [--trace-out FILE]\n",
                   argv[0]);
            return 0;
        }
    }

    if (num_chairs < 1) num_chairs = 1;
    if (num_chairs > MAX_CHAIRS) num_chairs = MAX_CHAIRS;
    if (total_customers < 1) total_customers = 1;
    if (total_customers > 40) total_customers = 40;
    if (!tui_is_tty()) plain = true;

    ipc_install_stop_handler(&g_stop);

    pid_t mypid = getpid();
    char n_shm[64], n_cust[64], n_barb[64], n_mtx[64], n_tr[64];
    snprintf(n_shm,  sizeof(n_shm),  "barb_shm_%d",  (int)mypid);
    snprintf(n_cust, sizeof(n_cust), "barb_cust_%d", (int)mypid);
    snprintf(n_barb, sizeof(n_barb), "barb_barb_%d", (int)mypid);
    snprintf(n_mtx,  sizeof(n_mtx),  "barb_mtx_%d",  (int)mypid);
    snprintf(n_tr,   sizeof(n_tr),   "barb_tr_%d",   (int)mypid);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, n_shm, sizeof(barber_shm_t)) != 0) return 1;
    barber_shm_t *shm = (barber_shm_t *)shm_obj.addr;
    shm->num_chairs = num_chairs;

    ipc_trace_t tr;
    bool use_tr = (ipc_trace_create(&tr, n_tr, "Sleeping Barber IPC") == 0);

    ipc_sem_t *sem_cust = ipc_sem_create(backend, n_cust, 0);
    ipc_sem_t *sem_barb = ipc_sem_create(backend, n_barb, 0);
    ipc_sem_t *sem_mtx  = ipc_sem_create(backend, n_mtx,  1);
    if (!sem_cust || !sem_barb || !sem_mtx) {
        ipc_sem_destroy(sem_cust);
        ipc_sem_destroy(sem_barb);
        ipc_sem_destroy(sem_mtx);
        if (use_tr) ipc_trace_destroy(&tr);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    pid_t barber_pid = fork();
    if (barber_pid == 0) {
        run_barber_proc(shm, backend, n_cust, n_barb, n_mtx, use_tr ? n_tr : NULL, cut_ms);
    }
    shm->barber_pid = barber_pid;

    tui_frame_t frame;
    tui_frame_init(&frame, 12288);
    if (!plain) tui_enter_live();

    uint64_t t0 = ipc_now_ms();
    pid_t cust_pids[40] = {0};
    int spawned = 0;
    uint64_t next_spawn = t0 + 30;
    int alive_cust = 0;
    bool closing_sent = false;

    while ((spawned < total_customers || alive_cust > 0 || !closing_sent) && !g_stop) {
        uint64_t now = ipc_now_ms();
        if (spawned < total_customers && now >= next_spawn) {
            int cid = spawned + 1;
            pid_t cp = fork();
            if (cp == 0) {
                run_customer_proc(shm, cid, backend, n_cust, n_barb, n_mtx, use_tr ? n_tr : NULL);
            }
            cust_pids[spawned++] = cp;
            alive_cust++;
            next_spawn = now + (uint64_t)arrival_ms;
        }

        for (int i = 0; i < spawned; i++) {
            if (cust_pids[i] > 0 && waitpid(cust_pids[i], NULL, WNOHANG) > 0) {
                cust_pids[i] = 0;
                alive_cust--;
            }
        }

        if (spawned == total_customers && alive_cust == 0 && !closing_sent) {
            /* All customers processed -> signal barber shop closing */
            while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
            shm->shop_closing = 1;
            ipc_sem_post(sem_mtx);
            ipc_sem_post(sem_cust); /* Wake sleeping barber to exit cleanly */
            closing_sent = true;
        }

        if (!plain) {
            render_barber_tui(&frame, shm, backend, sem_cust, sem_barb, total_customers, t0);
            ipc_sleep_ms(50);
        } else {
            ipc_sleep_ms(5);
        }
    }

    if (g_stop) {
        for (int i = 0; i < spawned; i++) if (cust_pids[i] > 0) kill(cust_pids[i], SIGTERM);
        kill(barber_pid, SIGTERM);
    }
    for (int i = 0; i < spawned; i++) if (cust_pids[i] > 0) waitpid(cust_pids[i], NULL, 0);
    waitpid(barber_pid, NULL, 0);

    if (!plain) {
        render_barber_tui(&frame, shm, backend, sem_cust, sem_barb, total_customers, t0);
        tui_exit_live();
    }

    if (use_tr && trace_out) {
        if (ipc_trace_export_chrome_json(&tr, trace_out) == 0) {
            printf("Exported Chrome/Perfetto trace to: %s\n", trace_out);
        }
    }

    bool ok = !g_stop &&
              (shm->served_count + shm->balked_count == total_customers) &&
              (shm->served_count > 0) &&
              (shm->waiting == 0) &&
              (shm->invariant_violations == 0);

    printf("\n" ANSI_BOLD "=== SLEEPING BARBER SUMMARY ===" ANSI_RESET "\n");
    printf("  Backend    : %s | Chairs: %d | Total Customers: %d\n",
           ipc_backend_name(backend), num_chairs, total_customers);
    printf("  Served     : %d | Balked (Shop Full): %d | Violations: %d\n",
           shm->served_count, shm->balked_count, shm->invariant_violations);
    printf("  Result     : %s\n\n",
           ok ? ANSI_BGREEN "PASS (Conservation of customers & zero chair overflow)" ANSI_RESET
              : (g_stop ? ANSI_YELLOW "STOPPED" ANSI_RESET : ANSI_BRED "FAIL" ANSI_RESET));

    tui_frame_free(&frame);
    ipc_sem_destroy(sem_cust);
    ipc_sem_destroy(sem_barb);
    ipc_sem_destroy(sem_mtx);
    if (use_tr) ipc_trace_destroy(&tr);
    ipc_shm_destroy(&shm_obj);
    return (ok || g_stop) ? 0 : 1;
}
