/*
 * Demo 4: System V Exclusive Features
 *   Part A: Atomic Multi-Semaphore Dining Philosophers (single semop with nsops=2)
 *           + Optional --deadlock mode contrasting non-atomic fork acquisition
 *   Part B: Wait-For-Zero (sem_op == 0) Multi-Process Startup Barrier
 *
 * POSIX semaphores only operate on 1 semaphore at a time (+/-1).
 * System V semaphore sets allow atomic multi-semaphore transactions and zero-wait!
 */

#include "common.h"
#include "ipc_sem.h"
#include "sysv_sem.h"
#include "tui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define NUM_PHIL 5

typedef enum {
    PH_THINKING = 0,
    PH_HUNGRY,
    PH_HOLDING_LEFT,
    PH_EATING,
    PH_DEADLOCKED,
    PH_DONE
} phil_state_t;

typedef struct {
    pid_t pid[NUM_PHIL];
    atomic_int state[NUM_PHIL];
    atomic_int meals[NUM_PHIL];
    atomic_int fork_owner[NUM_PHIL]; /* -1 = free, 0..4 = philosopher index */
    atomic_int fork_violations;
    atomic_int deadlocks_detected;
} dining_shm_t;

static volatile sig_atomic_t g_stop = 0;

static const char *phil_state_str(phil_state_t s) {
    switch (s) {
        case PH_THINKING:     return ANSI_CYAN    "THINKING     " ANSI_RESET;
        case PH_HUNGRY:       return ANSI_BYELLOW "HUNGRY       " ANSI_RESET;
        case PH_HOLDING_LEFT: return ANSI_MAGENTA "HOLD_LEFT... " ANSI_RESET;
        case PH_EATING:       return ANSI_BGREEN  "EATING       " ANSI_RESET;
        case PH_DEADLOCKED:   return ANSI_BRED    "DEADLOCKED!  " ANSI_RESET;
        case PH_DONE:         return ANSI_GREEN   "DONE         " ANSI_RESET;
        default:              return "UNKNOWN      ";
    }
}

static void render_dining(tui_frame_t *f, dining_shm_t *shm, int semid,
                          bool deadlock_mode, int target_meals, uint64_t start_ms) {
    tui_frame_reset(f);
    char sub[128];
    snprintf(sub, sizeof(sub), "Mode: %s | SysV semid=%d (nsems=%d) | Elapsed: %.1fs",
             deadlock_mode ? "NAIVE NON-ATOMIC (Deadlock Demonstration)"
                           : "SYSV ATOMIC BATCH semop(nsops=2) (Deadlock-Free)",
             semid, NUM_PHIL, (double)(ipc_now_ms() - start_ms) / 1000.0);
    tui_append_banner(f, "DEMO 4A: SYSTEM V ATOMIC MULTI-SEMAPHORE DINING PHILOSOPHERS", sub, 86);

    tui_frame_printf(f, "\n" ANSI_BWHITE " [1] System V Semaphore Set (5 Forks in 1 Kernel Array)" ANSI_RESET "\n   ");
    for (int i = 0; i < NUM_PHIL; i++) {
        int val = sysv_sem_getval(semid, (unsigned short)i);
        int owner = atomic_load(&shm->fork_owner[i]);
        if (val == 0 && owner >= 0) {
            tui_frame_printf(f, ANSI_BRED "[Fork %d: P%d] " ANSI_RESET, i, owner);
        } else {
            tui_frame_printf(f, ANSI_BGREEN "[Fork %d:FREE] " ANSI_RESET, i);
        }
    }
    tui_frame_printf(f, "\n\n");

    tui_append_rule(f, 86);
    tui_frame_printf(f, ANSI_BWHITE " [2] Philosopher Processes (Each needs Fork[i] AND Fork[(i+1)%%5])" ANSI_RESET "\n");
    for (int i = 0; i < NUM_PHIL; i++) {
        phil_state_t st = (phil_state_t)atomic_load(&shm->state[i]);
        int meals = atomic_load(&shm->meals[i]);
        tui_frame_printf(f, "   Philosopher P%d (PID %-6d) | Needs F%d+F%d | State: %s | Meals: %2d/%-2d ",
                         i, (int)shm->pid[i], i, (i + 1) % NUM_PHIL,
                         phil_state_str(st), meals, target_meals);
        tui_append_bar(f, meals, target_meals, 14, ANSI_GREEN);
        tui_frame_printf(f, "\n");
    }

    tui_append_rule(f, 86);
    tui_frame_printf(f, "   Fork Collisions: %s%d" ANSI_RESET " | Deadlocks Detected (via semtimedop): %s%d" ANSI_RESET "\n",
                     atomic_load(&shm->fork_violations) == 0 ? ANSI_GREEN : ANSI_BRED,
                     atomic_load(&shm->fork_violations),
                     atomic_load(&shm->deadlocks_detected) == 0 ? ANSI_GREEN : ANSI_BRED,
                     atomic_load(&shm->deadlocks_detected));

    tui_frame_flush(f, true);
}

static void run_philosopher_atomic(dining_shm_t *shm, int id, int semid, int target_meals, int work_ms) {
    unsigned short left  = (unsigned short)id;
    unsigned short right = (unsigned short)((id + 1) % NUM_PHIL);
    uint32_t rng = (uint32_t)(getpid() * 12347U + (uint32_t)id * 97U);

    struct sembuf take_both[2] = {
        { .sem_num = left,  .sem_op = -1, .sem_flg = SEM_UNDO },
        { .sem_num = right, .sem_op = -1, .sem_flg = SEM_UNDO }
    };
    struct sembuf put_both[2] = {
        { .sem_num = left,  .sem_op = +1, .sem_flg = SEM_UNDO },
        { .sem_num = right, .sem_op = +1, .sem_flg = SEM_UNDO }
    };

    for (int m = 0; m < target_meals && !g_stop; m++) {
        atomic_store(&shm->state[id], PH_THINKING);
        if (work_ms > 0) {
            ipc_sleep_ms((uint64_t)(work_ms / 2 + (int)(ipc_rand_next(&rng) % (uint32_t)work_ms)));
        }

        atomic_store(&shm->state[id], PH_HUNGRY);
        /* ATOMIC ALL-OR-NOTHING ACQUISITION OF BOTH FORKS IN 1 SYSCALL! */
        while (sysv_sem_op_batch(semid, take_both, 2) == -1) {
            if (errno == EINTR && !g_stop) continue;
            goto exit_phil;
        }

        /* Verify neither fork was owned by someone else */
        int prev_l = atomic_exchange(&shm->fork_owner[left], id);
        int prev_r = atomic_exchange(&shm->fork_owner[right], id);
        if (prev_l != -1 || prev_r != -1) {
            atomic_fetch_add(&shm->fork_violations, 1);
        }

        atomic_store(&shm->state[id], PH_EATING);
        if (work_ms > 0) {
            ipc_sleep_ms((uint64_t)(work_ms / 2 + (int)(ipc_rand_next(&rng) % (uint32_t)work_ms)));
        }
        atomic_fetch_add(&shm->meals[id], 1);

        atomic_store(&shm->fork_owner[left], -1);
        atomic_store(&shm->fork_owner[right], -1);

        /* ATOMIC RELEASE OF BOTH FORKS */
        sysv_sem_op_batch(semid, put_both, 2);
    }

exit_phil:
    atomic_store(&shm->state[id], PH_DONE);
    _exit(0);
}

static void run_philosopher_deadlock(dining_shm_t *shm, int id, int semid) {
    unsigned short left  = (unsigned short)id;
    unsigned short right = (unsigned short)((id + 1) % NUM_PHIL);

    /* Step 1: Every philosopher grabs LEFT fork simultaneously */
    atomic_store(&shm->state[id], PH_HUNGRY);
    if (sysv_sem_wait(semid, left, true) == 0) {
        atomic_store(&shm->fork_owner[left], id);
        atomic_store(&shm->state[id], PH_HOLDING_LEFT);

        /* Deliberate pause so all 5 hold their left fork -> Circular Wait! */
        ipc_sleep_ms(300);

        /* Step 2: Try to grab RIGHT fork with 1200ms watchdog timeout */
        if (sysv_sem_timedwait_ms(semid, right, 1200, true) == -1 && errno == ETIMEDOUT) {
            atomic_store(&shm->state[id], PH_DEADLOCKED);
            atomic_fetch_add(&shm->deadlocks_detected, 1);
            ipc_sleep_ms(400);
        } else {
            atomic_store(&shm->fork_owner[right], id);
            atomic_store(&shm->state[id], PH_EATING);
            ipc_sleep_ms(100);
            atomic_store(&shm->fork_owner[right], -1);
            sysv_sem_post(semid, right, true);
        }
        atomic_store(&shm->fork_owner[left], -1);
        sysv_sem_post(semid, left, true);
    }
    _exit(0);
}

static int run_dining_part(bool deadlock_mode, int target_meals, int work_ms, bool plain) {
    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "dining_shm_%d", (int)getpid());

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_name, sizeof(dining_shm_t)) != 0) {
        perror("ipc_shm_create");
        return 1;
    }
    dining_shm_t *shm = (dining_shm_t *)shm_obj.addr;
    for (int i = 0; i < NUM_PHIL; i++) {
        atomic_init(&shm->fork_owner[i], -1);
        atomic_init(&shm->state[i], PH_THINKING);
        atomic_init(&shm->meals[i], 0);
    }

    sysv_sem_t forks;
    if (sysv_sem_create_private(&forks, NUM_PHIL, NULL, 1) != 0) {
        perror("sysv_sem_create_private");
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    for (int i = 0; i < NUM_PHIL; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            if (deadlock_mode) run_philosopher_deadlock(shm, i, forks.semid);
            else run_philosopher_atomic(shm, i, forks.semid, target_meals, work_ms);
        }
        shm->pid[i] = pid;
    }

    tui_frame_t frame;
    tui_frame_init(&frame, 8192);
    if (!plain) tui_enter_live();

    uint64_t t0 = ipc_now_ms();
    int alive = NUM_PHIL;
    pid_t pending[NUM_PHIL];
    memcpy(pending, shm->pid, sizeof(pending));

    while (alive > 0 && !g_stop) {
        for (int i = 0; i < NUM_PHIL; i++) {
            if (pending[i] > 0 && waitpid(pending[i], NULL, WNOHANG) > 0) {
                pending[i] = 0;
                alive--;
            }
        }
        if (!plain) {
            render_dining(&frame, shm, forks.semid, deadlock_mode, target_meals, t0);
            ipc_sleep_ms(60);
        } else {
            ipc_sleep_ms(10);
        }
    }

    if (g_stop) {
        for (int i = 0; i < NUM_PHIL; i++) if (pending[i] > 0) kill(pending[i], SIGTERM);
    }
    for (int i = 0; i < NUM_PHIL; i++) if (pending[i] > 0) waitpid(pending[i], NULL, 0);

    if (!plain) {
        render_dining(&frame, shm, forks.semid, deadlock_mode, target_meals, t0);
        tui_exit_live();
    }

    int total_meals = 0;
    for (int i = 0; i < NUM_PHIL; i++) total_meals += atomic_load(&shm->meals[i]);
    int viols = atomic_load(&shm->fork_violations);
    int dlocks = atomic_load(&shm->deadlocks_detected);

    printf("\n" ANSI_BOLD "=== DEMO 4A SUMMARY (%s) ===" ANSI_RESET "\n",
           deadlock_mode ? "NAIVE DEADLOCK MODE" : "ATOMIC BATCH SEMOP MODE");
    if (deadlock_mode) {
        printf("  Deadlocked Philosophers Detected: %s%d / %d" ANSI_RESET
               " (circular wait caught by semtimedop watchdog)\n\n",
               dlocks > 0 ? ANSI_BRED : ANSI_YELLOW, dlocks, NUM_PHIL);
    } else {
        bool ok = (total_meals == NUM_PHIL * target_meals) && (viols == 0);
        printf("  Total Meals Served : %d / %d\n", total_meals, NUM_PHIL * target_meals);
        printf("  Fork Collisions    : %d\n", viols);
        printf("  Result             : %s\n\n",
               ok ? ANSI_BGREEN "PASS (Deadlock-free atomic multi-semaphore acquisition!)" ANSI_RESET
                  : ANSI_BRED "FAIL" ANSI_RESET);
    }

    tui_frame_free(&frame);
    sysv_sem_destroy(&forks);
    ipc_shm_destroy(&shm_obj);

    if (deadlock_mode) return (dlocks > 0) ? 0 : 1;
    return (total_meals == NUM_PHIL * target_meals && viols == 0) ? 0 : 1;
}

/* Part B: System V Wait-For-Zero (sem_op == 0) Multi-Process Startup Barrier */
static int run_wait_zero_barrier(int n_workers, int step_ms) {
    printf(ANSI_BCYAN "══════════════════════════════════════════════════════════════════════════════════════\n");
    printf(" DEMO 4B: SYSTEM V WAIT-FOR-ZERO (sem_op == 0) MULTI-PROCESS BARRIER\n");
    printf("══════════════════════════════════════════════════════════════════════════════════════\n" ANSI_RESET);
    printf("  Coordinator initializes sem[0] = %d (worker count) and calls semop(sem_op = 0).\n", n_workers);
    printf("  Kernel blocks Coordinator until ALL %d workers decrement sem[0] down to 0!\n\n", n_workers);

    sysv_sem_t barrier;
    if (sysv_sem_create_private(&barrier, 1, NULL, (unsigned short)n_workers) != 0) {
        perror("sysv_sem_create_private");
        return 1;
    }

    pid_t pids[16] = {0};
    for (int i = 0; i < n_workers; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            ipc_sleep_ms((uint64_t)((i + 1) * step_ms));
            sysv_sem_meta_t meta;
            sysv_sem_get_meta(barrier.semid, 0, &meta);
            printf("  [Worker %d | PID %d] Initialization complete -> sem_op=-1 "
                   "(semval %d -> %d | coordinator waiting on zero: semzcnt=%d)\n",
                   i + 1, (int)getpid(), meta.semval, meta.semval - 1, meta.semzcnt);
            fflush(stdout);
            sysv_sem_wait(barrier.semid, 0, false); /* Decrement by 1 */
            _exit(0);
        }
        pids[i] = pid;
    }

    uint64_t t0 = ipc_now_ms();
    printf(ANSI_BYELLOW "  [Coordinator | PID %d] Calling sysv_sem_wait_zero() (sem_op = 0)..." ANSI_RESET "\n",
           (int)getpid());
    fflush(stdout);

    int rc = sysv_sem_timedwait_zero_ms(barrier.semid, 0, 5000);
    uint64_t elapsed = ipc_now_ms() - t0;

    for (int i = 0; i < n_workers; i++) {
        if (pids[i] > 0) waitpid(pids[i], NULL, 0);
    }

    int final_val = sysv_sem_getval(barrier.semid, 0);
    sysv_sem_destroy(&barrier);

    if (rc == 0 && final_val == 0) {
        printf(ANSI_BGREEN "\n  [Coordinator] UNBLOCKED automatically when semval reached 0! (waited %llu ms) — PASS\n\n" ANSI_RESET,
               (unsigned long long)elapsed);
        return 0;
    }
    printf(ANSI_BRED "\n  [Coordinator] Barrier failed (rc=%d, errno=%d, val=%d) — FAIL\n\n" ANSI_RESET,
           rc, errno, final_val);
    return 1;
}

static void usage(const char *prog) {
    printf("Usage: %s [--mode atomic|deadlock|barrier|all] [--meals N] [--speed fast|normal] [--plain]\n", prog);
}

int main(int argc, char **argv) {
    const char *mode = "all";
    int meals = 5;
    int work_ms = 140;
    int barrier_step_ms = 120;
    bool plain = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) mode = argv[++i];
        else if (strcmp(argv[i], "--meals") == 0 && i + 1 < argc) meals = atoi(argv[++i]);
        else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            if (strcmp(argv[++i], "fast") == 0) { work_ms = 5; barrier_step_ms = 20; }
        } else if (strcmp(argv[i], "--plain") == 0) plain = true;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
    }
    if (!tui_is_tty()) plain = true;
    ipc_install_stop_handler(&g_stop);

    int rc = 0;
    if (strcmp(mode, "atomic") == 0) {
        rc = run_dining_part(false, meals, work_ms, plain);
    } else if (strcmp(mode, "deadlock") == 0) {
        rc = run_dining_part(true, 1, work_ms, plain);
    } else if (strcmp(mode, "barrier") == 0) {
        rc = run_wait_zero_barrier(5, barrier_step_ms);
    } else {
        rc |= run_dining_part(false, meals, work_ms, plain);
        if (!g_stop) rc |= run_wait_zero_barrier(5, barrier_step_ms);
    }
    return rc;
}
