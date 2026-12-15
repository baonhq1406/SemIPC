/*
 * Demo 9: Multi-Process IPC Semaphore Wait-For-Graph Deadlock Detector & Recovery
 *
 * Inspired by PostgreSQL's src/backend/storage/lmgr/deadlock.c and Linux lockdep:
 *   - 3 independent processes acquire binary IPC semaphores in a cyclic order:
 *       P0 holds Sem_A -> waits for Sem_B
 *       P1 holds Sem_B -> waits for Sem_C
 *       P2 holds Sem_C -> waits for Sem_A
 *   - Watchdog runs DFS cycle detection on the shared-memory Wait-For Graph (WFG),
 *     identifies the exact cycle, selects the youngest process as victim, and
 *     aborts its wait with SIGUSR1 (EDEADLK rollback) -> victim releases its lock,
 *     backs off, retries, and ALL 3 processes finish cleanly!
 */

#include "common.h"
#include "ipc_sem.h"
#include "sem_deadlock.h"
#include "tui.h"

#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_abort_deadlock = 0;

static void deadlock_abort_handler(int sig) {
    (void)sig;
    g_abort_deadlock = 1;
}

typedef struct {
    atomic_int phase1_held;
    atomic_int completed;
    atomic_int rollbacks;
} dl_demo_shm_t;

static void run_worker(int idx, int first_sem, int second_sem,
                       ipc_backend_t backend, const char *wfg_name,
                       const char *sem_logical[3], const char *sem_display[3],
                       dl_demo_shm_t *dshm) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = deadlock_abort_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* NO SA_RESTART so SIGUSR1 interrupts blocked ipc_sem_wait! */
    sigaction(SIGUSR1, &sa, NULL);

    ipc_wfg_t wfg;
    if (ipc_wfg_open(&wfg, backend, wfg_name) != 0) _exit(2);

    ipc_sem_t *sems[3];
    for (int i = 0; i < 3; i++) {
        sems[i] = ipc_sem_open_existing(backend, sem_logical[i]);
        if (!sems[i]) _exit(3);
    }

    char label[16];
    snprintf(label, sizeof(label), "Proc-%d", idx);
    int my_pidx = ipc_wfg_register_proc(&wfg, getpid(), label);

    bool first_attempt = true;
    for (int attempt = 1; attempt <= 5; attempt++) {
        g_abort_deadlock = 0;

        /* Acquire first semaphore */
        ipc_wfg_on_wait_start(&wfg, my_pidx, first_sem);
        while (ipc_sem_wait(sems[first_sem]) == -1) {
            if (errno == EINTR && !g_abort_deadlock) continue;
            ipc_wfg_on_wait_abort(&wfg, my_pidx);
            break;
        }
        if (g_abort_deadlock) {
            ipc_sleep_ms(120);
            continue;
        }
        ipc_wfg_on_acquired(&wfg, my_pidx, first_sem);
        printf("  [%s | PID %d] Acquired %s (attempt %d)\n",
               label, (int)getpid(), sem_display[first_sem], attempt);
        fflush(stdout);

        if (first_attempt) {
            /* Synchronize on attempt 1 so all 3 hold their 1st lock -> guaranteed cycle! */
            atomic_fetch_add(&dshm->phase1_held, 1);
            while (atomic_load(&dshm->phase1_held) < 3) ipc_sleep_ms(5);
            first_attempt = false;
        }

        /* Now request second semaphore (creates circular wait on attempt 1!) */
        printf("  [%s | PID %d] Requesting %s (while holding %s)...\n",
               label, (int)getpid(), sem_display[second_sem], sem_display[first_sem]);
        fflush(stdout);

        ipc_wfg_on_wait_start(&wfg, my_pidx, second_sem);
        int rc = ipc_sem_wait(sems[second_sem]);
        if (rc == -1 && (errno == EINTR || g_abort_deadlock)) {
            /* Victim aborted by Deadlock Detector -> rollback first lock & backoff! */
            ipc_wfg_on_wait_abort(&wfg, my_pidx);
            ipc_wfg_on_released(&wfg, my_pidx, first_sem);
            ipc_sem_post(sems[first_sem]);
            atomic_fetch_add(&dshm->rollbacks, 1);
            printf(ANSI_BYELLOW "  [%s | PID %d] EDEADLK victim abort! Released %s, backing off to retry...\n" ANSI_RESET,
                   label, (int)getpid(), sem_display[first_sem]);
            fflush(stdout);
            ipc_sleep_ms(180);
            continue;
        }

        ipc_wfg_on_acquired(&wfg, my_pidx, second_sem);
        printf(ANSI_BGREEN "  [%s | PID %d] Acquired BOTH %s & %s -> Critical Section DONE!\n" ANSI_RESET,
               label, (int)getpid(), sem_display[first_sem], sem_display[second_sem]);
        fflush(stdout);
        ipc_sleep_ms(30);

        /* Release both locks cleanly */
        ipc_wfg_on_released(&wfg, my_pidx, second_sem);
        ipc_sem_post(sems[second_sem]);
        ipc_wfg_on_released(&wfg, my_pidx, first_sem);
        ipc_sem_post(sems[first_sem]);

        atomic_fetch_add(&dshm->completed, 1);
        break;
    }

    for (int i = 0; i < 3; i++) ipc_sem_close(sems[i]);
    ipc_wfg_close(&wfg);
    _exit(0);
}

int main(int argc, char **argv) {
    ipc_backend_t backend = IPC_BACKEND_CUSTOM_FUTEX;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) return 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--backend sysv|posix-named|posix-unnamed|futex]\n", argv[0]);
            return 0;
        }
    }

    tui_frame_t f;
    tui_frame_init(&f, 4096);
    char sub[128];
    snprintf(sub, sizeof(sub), "Backend: %s | PostgreSQL deadlock.c / Linux lockdep Wait-For-Graph Pattern",
             ipc_backend_short_name(backend));
    tui_append_banner(&f, "DEMO 9: MULTI-PROCESS WAIT-FOR-GRAPH DEADLOCK DETECTOR & RECOVERY", sub, 88);
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    pid_t me = getpid();
    char wfg_name[64], dshm_name[64];
    char sname0[64], sname1[64], sname2[64];
    snprintf(wfg_name,  sizeof(wfg_name),  "dl_wfg_%d",  (int)me);
    snprintf(dshm_name, sizeof(dshm_name), "dl_dshm_%d", (int)me);
    snprintf(sname0, sizeof(sname0), "dl_semA_%d", (int)me);
    snprintf(sname1, sizeof(sname1), "dl_semB_%d", (int)me);
    snprintf(sname2, sizeof(sname2), "dl_semC_%d", (int)me);
    const char *sem_logical[3] = { sname0, sname1, sname2 };
    const char *sem_display[3] = { "Sem_A", "Sem_B", "Sem_C" };

    ipc_shm_t dshm_obj;
    if (ipc_shm_create(&dshm_obj, dshm_name, sizeof(dl_demo_shm_t)) != 0) return 1;
    dl_demo_shm_t *dshm = (dl_demo_shm_t *)dshm_obj.addr;

    ipc_wfg_t wfg;
    if (ipc_wfg_create(&wfg, backend, wfg_name, 3, sem_display) != 0) {
        ipc_shm_destroy(&dshm_obj);
        return 1;
    }

    ipc_sem_t *sems[3];
    for (int i = 0; i < 3; i++) {
        sems[i] = ipc_sem_create(backend, sem_logical[i], 1);
    }

    printf("\n" ANSI_BCYAN ">>> Spawning 3 processes with cyclic lock order (P0:A->B, P1:B->C, P2:C->A)..." ANSI_RESET "\n");
    pid_t pids[3];
    for (int i = 0; i < 3; i++) {
        pids[i] = fork();
        if (pids[i] == 0) {
            run_worker(i, i, (i + 1) % 3, backend, wfg_name, sem_logical, sem_display, dshm);
        }
    }

    /* Watchdog Deadlock Detector Loop */
    int cycles_detected = 0;
    int alive = 3;
    pid_t pending[3] = { pids[0], pids[1], pids[2] };
    uint64_t deadline = ipc_now_ms() + 4000;

    while (alive > 0 && ipc_now_ms() < deadline) {
        for (int i = 0; i < 3; i++) {
            if (pending[i] > 0 && waitpid(pending[i], NULL, WNOHANG) > 0) {
                pending[i] = 0;
                alive--;
            }
        }
        if (alive == 0) break;

        wfg_cycle_t cyc;
        if (ipc_wfg_detect_cycle(&wfg, &cyc) > 0 && cyc.found) {
            cycles_detected++;
            char chain[512];
            ipc_wfg_format_cycle(&wfg, &cyc, chain, sizeof(chain));
            printf("\n" ANSI_BRED "  [DEADLOCK DETECTOR] CYCLE DETECTED (length=%d)!" ANSI_RESET "\n", cyc.len);
            printf("    %s\n", chain);
            printf(ANSI_BYELLOW "  [DEADLOCK DETECTOR] Selecting youngest victim PID %d -> sending SIGUSR1 (EDEADLK abort)...\n\n" ANSI_RESET,
                   (int)cyc.victim_pid);
            fflush(stdout);
            kill(cyc.victim_pid, SIGUSR1);
            ipc_sleep_ms(120);
        } else {
            ipc_sleep_ms(25);
        }
    }

    for (int i = 0; i < 3; i++) {
        if (pending[i] > 0) { kill(pending[i], SIGKILL); waitpid(pending[i], NULL, 0); }
    }

    int comp = atomic_load(&dshm->completed);
    int rbks = atomic_load(&dshm->rollbacks);
    bool ok = (cycles_detected >= 1 && rbks >= 1 && comp == 3);

    printf("\n" ANSI_BOLD "=== WAIT-FOR-GRAPH DEADLOCK DETECTOR SUMMARY ===" ANSI_RESET "\n");
    printf("  Cycles Detected     : %d\n", cycles_detected);
    printf("  Victim Rollbacks    : %d\n", rbks);
    printf("  Processes Completed : %d / 3\n", comp);
    printf("  Overall Result      : %s\n\n",
           ok ? ANSI_BGREEN "PASS (Circular deadlock detected, broken via victim rollback, all 3 procs finished!)" ANSI_RESET
              : ANSI_BRED "FAIL" ANSI_RESET);

    for (int i = 0; i < 3; i++) ipc_sem_destroy(sems[i]);
    ipc_wfg_destroy(&wfg);
    ipc_shm_destroy(&dshm_obj);
    return ok ? 0 : 1;
}
