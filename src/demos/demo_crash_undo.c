/*
 * Demo 6: Process Crash Recovery — System V SEM_UNDO vs. Permanent Deadlock
 *
 * Kills a child process with uncatchable SIGKILL (-9) while it holds a binary
 * semaphore (semval = 0), comparing all 3 cases:
 *   1. POSIX Named Semaphore (no kernel undo)  -> semval stays 0 -> DEADLOCK (ETIMEDOUT)
 *   2. System V Semaphore WITHOUT SEM_UNDO     -> semval stays 0 -> DEADLOCK (ETIMEDOUT)
 *   3. System V Semaphore WITH SEM_UNDO        -> Kernel restores semval=1 -> RECOVERED!
 */

#include "common.h"
#include "posix_sem.h"
#include "sysv_sem.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    const char *scenario;
    int         val_before;
    int         val_after;
    bool        acquired;
    double      wait_ms;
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
    if (victim < 0) {
        perror("fork");
        close(pfd[0]);
        close(pfd[1]);
        posix_named_sem_destroy(&sem);
        return -1;
    }
    if (victim == 0) {
        close(pfd[0]);
        posix_named_sem_t csem;
        if (posix_named_sem_open(&csem, name) != 0) _exit(2);
        posix_named_sem_wait(&csem); /* Acquire lock: 1 -> 0 */
        char ok = '1';
        ssize_t n = write(pfd[1], &ok, 1);
        (void)n;
        close(pfd[1]);
        for (;;) pause(); /* Hold lock until killed by SIGKILL */
    }
    close(pfd[1]);
    char ready = 0;
    ssize_t n = read(pfd[0], &ready, 1);
    (void)n;
    close(pfd[0]);

    int val_before = -1, val_after = -1;
    posix_named_sem_getvalue(&sem, &val_before);
    printf("  [Case 1: POSIX Named]   Victim PID %d holds lock (semval=%d) -> kill -9...\n",
           (int)victim, val_before);

    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);

    posix_named_sem_getvalue(&sem, &val_after);
    printf("  [Case 1: POSIX Named]   After SIGKILL: semval=%d (stuck at 0!)\n", val_after);

    uint64_t t0 = ipc_now_ns();
    int rc = posix_named_sem_timedwait_ms(&sem, timeout_ms);
    double dt = (double)(ipc_now_ns() - t0) / 1e6;

    row->scenario   = "POSIX Named Semaphore (no undo)";
    row->val_before = val_before;
    row->val_after  = val_after;
    row->acquired   = (rc == 0);
    row->wait_ms    = dt;
    row->outcome    = (rc == 0) ? "UNEXPECTED" : "DEADLOCKED (ETIMEDOUT)";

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
    if (victim < 0) {
        perror("fork");
        close(pfd[0]);
        close(pfd[1]);
        sysv_sem_destroy(&sem);
        return -1;
    }
    if (victim == 0) {
        close(pfd[0]);
        if (sysv_sem_wait(sem.semid, 0, use_undo) != 0) _exit(2);
        char ok = '1';
        ssize_t n = write(pfd[1], &ok, 1);
        (void)n;
        close(pfd[1]);
        for (;;) pause();
    }
    close(pfd[1]);
    char ready = 0;
    ssize_t n = read(pfd[0], &ready, 1);
    (void)n;
    close(pfd[0]);

    int val_before = sysv_sem_getval(sem.semid, 0);
    const char *tag = use_undo ? "Case 3: SysV + SEM_UNDO" : "Case 2: SysV (no undo) ";
    printf("  [%s] Victim PID %d holds lock (semval=%d) -> kill -9...\n",
           tag, (int)victim, val_before);

    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);

    int val_after = sysv_sem_getval(sem.semid, 0);
    printf("  [%s] After SIGKILL: semval=%d %s\n",
           tag, val_after,
           use_undo ? "(kernel applied semadj=+1 -> LOCK RESTORED!)" : "(stuck at 0!)");

    uint64_t t0 = ipc_now_ns();
    int rc = sysv_sem_timedwait_ms(sem.semid, 0, timeout_ms, use_undo);
    double dt = (double)(ipc_now_ns() - t0) / 1e6;

    row->scenario   = use_undo ? "System V Semaphore WITH SEM_UNDO"
                               : "System V Semaphore WITHOUT SEM_UNDO";
    row->val_before = val_before;
    row->val_after  = val_after;
    row->acquired   = (rc == 0);
    row->wait_ms    = dt;
    row->outcome    = use_undo ? (rc == 0 ? "AUTO-RECOVERED!" : "FAILED")
                               : (rc == 0 ? "UNEXPECTED" : "DEADLOCKED (ETIMEDOUT)");

    if (rc == 0) sysv_sem_post(sem.semid, 0, use_undo);
    sysv_sem_destroy(&sem);
    return 0;
}

int main(int argc, char **argv) {
    uint64_t timeout_ms = 1000;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            timeout_ms = (uint64_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--fast") == 0) {
            timeout_ms = 300;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--timeout MS] [--fast]\n", argv[0]);
            return 0;
        }
    }

    printf("=====================================================================================\n");
    printf(" DEMO 6: SIGKILL (-9) CRASH RECOVERY — SYSTEM V SEM_UNDO vs. POSIX (%s)\n",
           IPC_OS_NAME);
    printf("=====================================================================================\n\n");

    crash_row_t rows[3];
    if (test_posix_crash(timeout_ms, &rows[0]) != 0) return 1;
    printf("\n");
    if (test_sysv_crash(false, timeout_ms, &rows[1]) != 0) return 1;
    printf("\n");
    if (test_sysv_crash(true, timeout_ms, &rows[2]) != 0) return 1;

    printf("\n%-36s | %6s | %5s | %9s | %s\n",
           "Semaphore Configuration", "Before", "After", "Wait (ms)", "Result");
    printf("-------------------------------------+--------+-------+-----------+------------------------\n");
    for (int i = 0; i < 3; i++) {
        printf("%-36s | %6d | %5d | %9.2f | %s\n",
               rows[i].scenario, rows[i].val_before, rows[i].val_after,
               rows[i].wait_ms, rows[i].outcome);
    }

    bool ok = (!rows[0].acquired) && (!rows[1].acquired) &&
              (rows[2].acquired && rows[2].val_after == 1);

    printf("\nKey Takeaway:\n");
    printf("  * POSIX semaphores have no kernel undo table; SIGKILL leaves semval=0 forever.\n");
    printf("  * System V SEM_UNDO tracks per-process semadj in the kernel (semexit() on NetBSD /\n");
    printf("    exit_sem() on Linux) and automatically reverts pending operations on crash.\n");
    printf("  * Verification: %s\n\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
