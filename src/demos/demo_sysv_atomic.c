/*
 * Demo 4: Exclusive System V Semaphore Capabilities
 *
 *   Part A: Dining Philosophers (5 processes, 1 System V array of 5 forks)
 *           - Atomic Mode   : semop(semid, ops, 2) acquires BOTH forks All-or-Nothing
 *                             -> breaks Coffman's Hold-and-Wait -> 0 Deadlocks!
 *           - Deadlock Mode : grabs left fork, pauses, waits for right fork with timeout
 *                             -> demonstrates Circular Wait (ETIMEDOUT).
 *
 *   Part B: Wait-For-Zero (sem_op == 0) Multi-Process Startup Barrier
 *           - Coordinator blocks on sem_op == 0 until ALL N workers decrement semval to 0.
 *
 * Neither atomic multi-semaphore transactions nor Wait-For-Zero exist in POSIX semaphores.
 */

#include "common.h"
#include "ipc_sem.h"
#include "sysv_sem.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define NUM_PHIL 5

typedef struct {
    atomic_int meals[NUM_PHIL];
    atomic_int fork_owner[NUM_PHIL]; /* -1 = free, 0..4 = philosopher */
    atomic_int fork_violations;
    atomic_int deadlocks_detected;
} dining_shm_t;

static void philosopher_atomic(dining_shm_t *shm, int id, int semid, int target_meals, int work_ms) {
    unsigned short left  = (unsigned short)id;
    unsigned short right = (unsigned short)((id + 1) % NUM_PHIL);
    uint32_t rng = (uint32_t)getpid() * 12347U + (uint32_t)id * 97U;

    struct sembuf take_both[2] = {
        { .sem_num = left,  .sem_op = -1, .sem_flg = SEM_UNDO },
        { .sem_num = right, .sem_op = -1, .sem_flg = SEM_UNDO }
    };
    struct sembuf put_both[2] = {
        { .sem_num = left,  .sem_op = +1, .sem_flg = SEM_UNDO },
        { .sem_num = right, .sem_op = +1, .sem_flg = SEM_UNDO }
    };

    for (int m = 0; m < target_meals; m++) {
        if (work_ms > 0) ipc_sleep_ms((uint64_t)(ipc_rand_next(&rng) % (uint32_t)work_ms));

        /* Acquire BOTH forks atomically in a single kernel semop(nsops=2) call */
        while (sysv_sem_op_batch(semid, take_both, 2) == -1 && errno == EINTR) {}

        int prev_l = atomic_exchange(&shm->fork_owner[left], id);
        int prev_r = atomic_exchange(&shm->fork_owner[right], id);
        if (prev_l != -1 || prev_r != -1) {
            atomic_fetch_add(&shm->fork_violations, 1);
        }

        if (work_ms > 0) ipc_sleep_ms((uint64_t)(work_ms / 2));
        atomic_fetch_add(&shm->meals[id], 1);

        atomic_store(&shm->fork_owner[left], -1);
        atomic_store(&shm->fork_owner[right], -1);
        sysv_sem_op_batch(semid, put_both, 2);
    }
    _exit(0);
}

static void philosopher_naive_deadlock(dining_shm_t *shm, int id, int semid, uint64_t tmo_ms) {
    unsigned short left  = (unsigned short)id;
    unsigned short right = (unsigned short)((id + 1) % NUM_PHIL);

    /* Step 1: Every philosopher acquires their LEFT fork first */
    if (sysv_sem_wait(semid, left, true) == 0) {
        atomic_store(&shm->fork_owner[left], id);
        /* Synchronize so all 5 hold their left fork simultaneously -> Circular Wait */
        ipc_sleep_ms(200);

        /* Step 2: Wait for RIGHT fork with watchdog timeout */
        if (sysv_sem_timedwait_ms(semid, right, tmo_ms, true) == -1 && errno == ETIMEDOUT) {
            atomic_fetch_add(&shm->deadlocks_detected, 1);
            printf("  [P%d | PID %d] Holding Fork %d, timed out waiting for Fork %d -> DEADLOCK!\n",
                   id, (int)getpid(), left, right);
            fflush(stdout);
        } else {
            sysv_sem_post(semid, right, true);
        }
        atomic_store(&shm->fork_owner[left], -1);
        sysv_sem_post(semid, left, true);
    }
    _exit(0);
}

static int run_dining(bool deadlock_mode, int meals, int work_ms, uint64_t tmo_ms) {
    printf("-------------------------------------------------------------------------------------\n");
    printf(" PART A: DINING PHILOSOPHERS — %s\n",
           deadlock_mode ? "NAIVE SEQUENTIAL (DEADLOCK DEMO)" : "SYSTEM V ATOMIC semop(nsops=2)");
    printf("-------------------------------------------------------------------------------------\n");

    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "dining_%d_%d", (int)getpid(), deadlock_mode ? 1 : 0);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_name, sizeof(dining_shm_t)) != 0) return 1;
    dining_shm_t *shm = (dining_shm_t *)shm_obj.addr;
    for (int i = 0; i < NUM_PHIL; i++) {
        atomic_init(&shm->fork_owner[i], -1);
        atomic_init(&shm->meals[i], 0);
    }

    /* Single System V semaphore array containing all 5 forks initialized to 1 */
    sysv_sem_t forks;
    if (sysv_sem_create_private(&forks, NUM_PHIL, NULL, 1) != 0) {
        perror("sysv_sem_create_private");
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    pid_t pids[NUM_PHIL] = {0};
    for (int i = 0; i < NUM_PHIL; i++) {
        pids[i] = fork();
        if (pids[i] < 0) {
            perror("fork philosopher");
        } else if (pids[i] == 0) {
            if (deadlock_mode) philosopher_naive_deadlock(shm, i, forks.semid, tmo_ms);
            else               philosopher_atomic(shm, i, forks.semid, meals, work_ms);
        }
    }
    for (int i = 0; i < NUM_PHIL; i++) {
        if (pids[i] > 0) waitpid(pids[i], NULL, 0);
    }

    int total_meals = 0;
    for (int i = 0; i < NUM_PHIL; i++) total_meals += atomic_load(&shm->meals[i]);
    int viols  = atomic_load(&shm->fork_violations);
    int dlocks = atomic_load(&shm->deadlocks_detected);

    sysv_sem_destroy(&forks);
    ipc_shm_destroy(&shm_obj);

    if (deadlock_mode) {
        printf("  Result: %d / %d philosophers hit circular wait (ETIMEDOUT) -> %s\n\n",
               dlocks, NUM_PHIL, dlocks > 0 ? "DEADLOCK PROVEN" : "UNEXPECTED");
        return dlocks > 0 ? 0 : 1;
    }

    bool ok = (total_meals == NUM_PHIL * meals && viols == 0);
    printf("  Meals served: %d / %d | Fork collisions: %d | Result: %s\n\n",
           total_meals, NUM_PHIL * meals, viols, ok ? "PASS (0 Deadlocks)" : "FAIL");
    return ok ? 0 : 1;
}

static int run_wait_for_zero(int n_workers, int step_ms) {
    printf("-------------------------------------------------------------------------------------\n");
    printf(" PART B: SYSTEM V WAIT-FOR-ZERO (sem_op == 0) MULTI-PROCESS BARRIER\n");
    printf("-------------------------------------------------------------------------------------\n");
    printf("  Coordinator initializes semval = %d and calls semop(sem_op = 0).\n", n_workers);
    printf("  Kernel blocks Coordinator until all %d workers decrement semval down to 0.\n\n", n_workers);

    sysv_sem_t barrier;
    if (sysv_sem_create_private(&barrier, 1, NULL, (unsigned short)n_workers) != 0) {
        perror("sysv_sem_create_private");
        return 1;
    }

    pid_t pids[16] = {0};
    for (int i = 0; i < n_workers; i++) {
        pids[i] = fork();
        if (pids[i] < 0) {
            perror("fork worker");
        } else if (pids[i] == 0) {
            ipc_sleep_ms((uint64_t)((i + 1) * step_ms));
            int before = sysv_sem_getval(barrier.semid, 0);
            int zcnt   = semctl(barrier.semid, 0, GETZCNT);
            printf("  [Worker %d | PID %d] Ready -> sem_op=-1 (semval %d -> %d | waiting-for-zero=%d)\n",
                   i + 1, (int)getpid(), before, before - 1, zcnt);
            fflush(stdout);
            sysv_sem_wait(barrier.semid, 0, false);
            _exit(0);
        }
    }

    uint64_t t0 = ipc_now_ms();
    printf("  [Coordinator | PID %d] Blocking on semop(sem_op = 0)...\n", (int)getpid());
    fflush(stdout);

    int rc = sysv_sem_timedwait_zero_ms(barrier.semid, 0, 5000);
    uint64_t elapsed = ipc_now_ms() - t0;

    for (int i = 0; i < n_workers; i++) {
        if (pids[i] > 0) waitpid(pids[i], NULL, 0);
    }

    int final_val = sysv_sem_getval(barrier.semid, 0);
    sysv_sem_destroy(&barrier);

    bool ok = (rc == 0 && final_val == 0);
    printf("\n  [Coordinator] Unblocked when semval reached %d (waited %llu ms) -> %s\n\n",
           final_val, (unsigned long long)elapsed, ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *mode = "all";
    int meals = 5, work_ms = 30, step_ms = 80;
    uint64_t tmo_ms = 600;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) mode = argv[++i];
        else if (strcmp(argv[i], "--meals") == 0 && i + 1 < argc) meals = atoi(argv[++i]);
        else if (strcmp(argv[i], "--fast") == 0) { work_ms = 5; step_ms = 20; tmo_ms = 350; }
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--mode all|atomic|deadlock|barrier] [--meals N] [--fast]\n", argv[0]);
            return 0;
        }
    }

    if (meals < 1) meals = 1;
    printf("=====================================================================================\n");
    printf(" DEMO 4: SYSTEM V EXCLUSIVE FEATURES — DINING PHILOSOPHERS & WAIT-FOR-ZERO (%s)\n",
           IPC_OS_NAME);
    printf("=====================================================================================\n\n");

    int rc = 0;
    if (strcmp(mode, "atomic") == 0) {
        rc = run_dining(false, meals, work_ms, tmo_ms);
    } else if (strcmp(mode, "deadlock") == 0) {
        rc = run_dining(true, meals, work_ms, tmo_ms);
    } else if (strcmp(mode, "barrier") == 0) {
        rc = run_wait_for_zero(4, step_ms);
    } else {
        rc |= run_dining(false, meals, work_ms, tmo_ms);
        rc |= run_dining(true, meals, work_ms, tmo_ms);
        rc |= run_wait_for_zero(4, step_ms);
    }
    return rc;
}
