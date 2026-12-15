/*
 * Demo 5: Process Crash Recovery — System V SEM_UNDO vs. Permanent Deadlock
 *
 * Simulates an uncatchable crash (SIGKILL / kill -9) of a process WHILE holding
 * a semaphore inside a critical section, comparing 3 cases:
 *   1. POSIX Named Semaphore (no kernel undo)   -> Next process DEADLOCKS (timeout)
 *   2. System V Semaphore WITHOUT SEM_UNDO      -> Next process DEADLOCKS (timeout)
 *   3. System V Semaphore WITH SEM_UNDO         -> Linux kernel auto-restores semval -> RECOVERED!
 */

#include "common.h"
#include "ipc_sem.h"
#include "posix_sem.h"
#include "sysv_sem.h"
#include "tui.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    const char *scenario;
    int val_before_kill;
    int val_after_kill;
    bool next_acquired;
    double acquire_ms;
    const char *outcome;
} crash_row_t;

static int test_posix_crash(uint64_t timeout_ms, crash_row_t *row) {
    char name[64];
    snprintf(name, sizeof(name), "crash_posix_%d", (int)getpid());
    posix_named_sem_t sem;
    if (posix_named_sem_create(&sem, name, 1) != 0) {
        perror("posix_named_sem_create");
        return -1;
    }

    int pfd[2];
    if (pipe(pfd) != 0) { posix_named_sem_destroy(&sem); return -1; }

    pid_t victim = fork();
    if (victim == 0) {
        close(pfd[0]);
        posix_named_sem_t csem;
        if (posix_named_sem_open(&csem, name) != 0) _exit(2);
        posix_named_sem_wait(&csem); /* Acquire lock: 1 -> 0 */
        char ok = '1';
        ssize_t unused = write(pfd[1], &ok, 1);
        (void)unused;
        close(pfd[1]);
        /* Stay inside critical section until SIGKILL arrives */
        for (;;) pause();
    }
    close(pfd[1]);
    char sig_byte = 0;
    ssize_t unused = read(pfd[0], &sig_byte, 1);
    (void)unused;
    close(pfd[0]);

    int val_before = -1, val_after = -1;
    posix_named_sem_getvalue(&sem, &val_before);
    printf("  [Case 1: POSIX Named]   Victim PID %d acquired lock (semval=%d) -> sending SIGKILL (-9)...\n",
           (int)victim, val_before);

    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);

    posix_named_sem_getvalue(&sem, &val_after);
    printf("  [Case 1: POSIX Named]   After SIGKILL: semval=%d (kernel did NOT auto-release)\n", val_after);
    printf("  [Case 1: POSIX Named]   Next worker calling sem_timedwait(%llums)...\n",
           (unsigned long long)timeout_ms);

    uint64_t t0 = ipc_now_ns();
    int rc = posix_named_sem_timedwait_ms(&sem, timeout_ms);
    double dt = (double)(ipc_now_ns() - t0) / 1e6;

    row->scenario = "POSIX Named Semaphore (no undo)";
    row->val_before_kill = val_before;
    row->val_after_kill = val_after;
    row->next_acquired = (rc == 0);
    row->acquire_ms = dt;
    row->outcome = (rc == 0) ? "UNEXPECTED" : "DEADLOCKED (ETIMEDOUT)";

    if (rc == 0) posix_named_sem_post(&sem);
    posix_named_sem_destroy(&sem);
    return 0;
}

static int test_sysv_crash(bool use_undo, uint64_t timeout_ms, crash_row_t *row) {
    sysv_sem_t sem;
    if (sysv_sem_create_private(&sem, 1, NULL, 1) != 0) {
        perror("sysv_sem_create_private");
        return -1;
    }

    int pfd[2];
    if (pipe(pfd) != 0) { sysv_sem_destroy(&sem); return -1; }

    pid_t victim = fork();
    if (victim == 0) {
        close(pfd[0]);
        if (sysv_sem_wait(sem.semid, 0, use_undo) != 0) _exit(2);
        char ok = '1';
        ssize_t unused = write(pfd[1], &ok, 1);
        (void)unused;
        close(pfd[1]);
        for (;;) pause();
    }
    close(pfd[1]);
    char sig_byte = 0;
    ssize_t unused = read(pfd[0], &sig_byte, 1);
    (void)unused;
    close(pfd[0]);

    sysv_sem_meta_t m_before, m_after;
    sysv_sem_get_meta(sem.semid, 0, &m_before);
    const char *tag = use_undo ? "Case 3: SysV + SEM_UNDO" : "Case 2: SysV (no undo) ";
    printf("  [%s] Victim PID %d acquired lock (semval=%d, sempid=%d) -> sending SIGKILL (-9)...\n",
           tag, (int)victim, m_before.semval, (int)m_before.sempid);

    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);

    sysv_sem_get_meta(sem.semid, 0, &m_after);
    printf("  [%s] After SIGKILL: semval=%d %s\n",
           tag, m_after.semval,
           use_undo ? ANSI_BGREEN "(KERNEL APPLIED semadj=+1 -> LOCK RESTORED!)" ANSI_RESET
                    : ANSI_BRED "(LOCK REMAINS STUCK AT 0!)" ANSI_RESET);

    uint64_t t0 = ipc_now_ns();
    int rc = sysv_sem_timedwait_ms(sem.semid, 0, timeout_ms, use_undo);
    double dt = (double)(ipc_now_ns() - t0) / 1e6;

    row->scenario = use_undo ? "System V Semaphore WITH SEM_UNDO" : "System V Semaphore WITHOUT SEM_UNDO";
    row->val_before_kill = m_before.semval;
    row->val_after_kill = m_after.semval;
    row->next_acquired = (rc == 0);
    row->acquire_ms = dt;
    row->outcome = use_undo ? (rc == 0 ? "AUTO-RECOVERED!" : "FAILED TO RECOVER")
                            : (rc == 0 ? "UNEXPECTED" : "DEADLOCKED (ETIMEDOUT)");

    if (rc == 0) sysv_sem_post(sem.semid, 0, use_undo);
    sysv_sem_destroy(&sem);
    return 0;
}

int main(int argc, char **argv) {
    uint64_t timeout_ms = 1200;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            timeout_ms = (uint64_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--fast") == 0) {
            timeout_ms = 350;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--timeout MS] [--fast]\n", argv[0]);
            return 0;
        }
    }

    tui_frame_t f;
    tui_frame_init(&f, 4096);
    tui_append_banner(&f, "DEMO 5: CRASH RECOVERY — LINUX KERNEL SEM_UNDO vs. DEADLOCK",
                      "Simulating uncatchable SIGKILL (-9) while a process holds an IPC Semaphore", 86);
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    printf("\n");
    crash_row_t rows[3];
    if (test_posix_crash(timeout_ms, &rows[0]) != 0) return 1;
    printf("\n");
    if (test_sysv_crash(false, timeout_ms, &rows[1]) != 0) return 1;
    printf("\n");
    if (test_sysv_crash(true, timeout_ms, &rows[2]) != 0) return 1;

    printf("\n" ANSI_BOLD "%-36s | %6s | %5s | %9s | %s\n" ANSI_RESET,
           "Semaphore Configuration", "Before", "After", "Wait (ms)", "Result");
    printf("─────────────────────────────────────┼────────┼───────┼───────────┼──────────────────────────\n");
    for (int i = 0; i < 3; i++) {
        const char *c = (i == 2) ? (rows[i].next_acquired ? ANSI_BGREEN : ANSI_BRED)
                                 : (!rows[i].next_acquired ? ANSI_BRED : ANSI_YELLOW);
        printf("%-36s | %6d | %5d | %9.2f | %s%s" ANSI_RESET "\n",
               rows[i].scenario, rows[i].val_before_kill, rows[i].val_after_kill,
               rows[i].acquire_ms, c, rows[i].outcome);
    }

    bool ok = (!rows[0].next_acquired) && (!rows[1].next_acquired) &&
              (rows[2].next_acquired && rows[2].val_after_kill == 1);

    printf("\n" ANSI_BWHITE "Architectural Insight:" ANSI_RESET "\n");
    printf("  • POSIX semaphores lack kernel-level undo tracking; a SIGKILL'd holder leaves semval=0 forever.\n");
    printf("  • System V's SEM_UNDO maintains a per-process kernel semadj table. On ANY termination\n");
    printf("    (even SIGKILL / OOM kill / segfault), exit_sem() in the Linux kernel reverts all\n");
    printf("    pending adjustments automatically, preventing permanent system-wide deadlocks!\n");
    printf("  • Verification: %s\n\n", ok ? ANSI_BGREEN "PASS" ANSI_RESET : ANSI_BRED "FAIL" ANSI_RESET);

    return ok ? 0 : 1;
}
