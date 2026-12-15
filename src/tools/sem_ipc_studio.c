/*
 * sem_ipc_studio — Interactive Presentation & Demo Control Center (v3.0)
 *
 * Unified CLI launcher for the 4-member Systems Programming capstone defense:
 *   - All 10 classic, kernel, WFG deadlock & real-world pitfall demos
 *   - Self-Healing IPC Job Cluster automated showcase (sem_jobd + sem_jobctl)
 *   - Unrelated Processes Resource Pool + Kernel Inspector
 *   - Pure-C Web Visualizer Dashboard (sem_webd on :8787)
 *   - 4-Backend Benchmark & Scaling Suite + 20-Test Verification Suite
 */

#include "common.h"
#include "ipc_sem.h"
#include "tui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void pause_for_user(void) {
    printf(ANSI_DIM "\nPress [Enter] to return to the Semaphores IPC Studio menu..." ANSI_RESET);
    fflush(stdout);
    int c;
    while ((c = getchar()) != '\n' && c != EOF) {}
}

static int run_cmd(const char *cmd) {
    printf(ANSI_DIM "\n$ %s\n" ANSI_RESET, cmd);
    fflush(stdout);
    return system(cmd);
}

static void run_pool_orchestrated_demo(ipc_backend_t backend) {
    const char *bk = ipc_backend_short_name(backend);
    printf("\n" ANSI_BCYAN "=== DEMO 6: UNRELATED PROCESSES IPC RESOURCE POOL (slots=2, 5 independent procs) ===" ANSI_RESET "\n");
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "./bin/sem_pool init --pool studio_demo --slots 2 --backend %s", bk);
    if (run_cmd(cmd) != 0) return;

    snprintf(cmd, sizeof(cmd),
             "./bin/sem_pool worker --pool studio_demo --id Client-A --hold 1600 & "
             "sleep 0.12; ./bin/sem_pool worker --pool studio_demo --id Client-B --hold 1600 & "
             "sleep 0.12; ./bin/sem_pool worker --pool studio_demo --id Client-C_TRY --try; "
             "./bin/sem_pool worker --pool studio_demo --id Client-D_TMO --timeout 350; "
             "./bin/sem_pool worker --pool studio_demo --id Client-E_WAIT --hold 600 & "
             "sleep 0.15; ./bin/sem_pool monitor --pool studio_demo --once; "
             "./bin/sem_inspect; wait");
    run_cmd(cmd);

    snprintf(cmd, sizeof(cmd), "./bin/sem_pool destroy --pool studio_demo --backend %s", bk);
    run_cmd(cmd);
}

static void run_job_cluster_showcase(ipc_backend_t backend) {
    const char *bk = ipc_backend_short_name(backend);
    printf("\n" ANSI_BCYAN "=== FLAGSHIP APP: SELF-HEALING IPC JOB CLUSTER (sem_jobd + sem_jobctl) ===" ANSI_RESET "\n");
    printf("  1. Starting 4-worker sem_jobd cluster (ipc_ringbuf + Fair ipc_rwlock + SysV SEM_UNDO leases)\n");
    printf("  2. Submitting 8 mixed compute jobs + 1 CRASH-TEST job (forces SIGKILL mid-job!)\n");
    printf("  3. Observing automatic kernel SEM_UNDO lease recovery, job requeue, & worker respawn!\n\n");

    char cmd[768];
    snprintf(cmd, sizeof(cmd),
             "./bin/sem_jobd --name showcase --workers 4 --backend %s --quiet & JPID=$!; "
             "sleep 0.25; "
             "./bin/sem_jobctl burst --name showcase --count 8 --type mixed; "
             "./bin/sem_jobctl submit --name showcase --type crash; "
             "sleep 1.2; "
             "./bin/sem_jobctl status --name showcase; "
             "./bin/sem_inspect; "
             "./bin/sem_jobctl shutdown --name showcase; "
             "wait $JPID",
             bk);
    run_cmd(cmd);
}

static void print_menu(ipc_backend_t backend) {
    if (tui_is_tty()) {
        printf("\033[2J\033[H");
    }
    tui_frame_t f;
    tui_frame_init(&f, 8192);
    char sub[128];
    snprintf(sub, sizeof(sub), "Topic #20 (4-Member Capstone v3.0) | Active Backend: %s",
             ipc_backend_short_name(backend));
    tui_append_banner(&f, "SEMAPHORES IN IPC — INTERACTIVE DEMO STUDIO (LTHT FINAL PROJECT)", sub, 90);

    tui_frame_printf(&f, "\n" ANSI_BWHITE " [Member 1 & 2] Core Synchronization & Classic IPC Problems:" ANSI_RESET "\n");
    tui_frame_printf(&f, "   " ANSI_BCYAN "[1]" ANSI_RESET " Demo 1: Race Condition (UNSAFE) vs. All 4 Semaphore Backends\n");
    tui_frame_printf(&f, "   " ANSI_BCYAN "[2]" ANSI_RESET " Demo 2: Multi-Process Producer-Consumer Ring Buffer (Live TUI) [%s]\n",
                     ipc_backend_short_name(backend));
    tui_frame_printf(&f, "   " ANSI_BCYAN "[3]" ANSI_RESET " Demo 3: Multi-Process Readers-Writers DB — Fair Turnstile [%s]\n",
                     ipc_backend_short_name(backend));
    tui_frame_printf(&f, "   " ANSI_BCYAN "[4]" ANSI_RESET " Demo 4A: System V Atomic Multi-Sem Dining Philosophers (Live TUI)\n");
    tui_frame_printf(&f, "   " ANSI_BCYAN "[5]" ANSI_RESET " Demo 4A-Deadlock: Naive Fork Pickup -> Real Deadlock Detection\n");
    tui_frame_printf(&f, "   " ANSI_BCYAN "[6]" ANSI_RESET " Demo 4B: System V Wait-For-Zero (sem_op == 0) Process Barrier\n");
    tui_frame_printf(&f, "   " ANSI_BCYAN "[7]" ANSI_RESET " Demo 5: SIGKILL Crash Recovery — SEM_UNDO vs. Permanent Deadlock\n");
    tui_frame_printf(&f, "   " ANSI_BCYAN "[8]" ANSI_RESET " Demo 8: Multi-Process Sleeping Barber Problem (Live TUI) [%s]\n",
                     ipc_backend_short_name(backend));
    tui_frame_printf(&f, "   " ANSI_BCYAN "[d]" ANSI_RESET " Demo 9: Wait-For-Graph IPC Deadlock Detector & Victim Recovery [%s]\n",
                     ipc_backend_short_name(backend));
    tui_frame_printf(&f, "   " ANSI_BCYAN "[f]" ANSI_RESET " Demo 10: Real-World Pitfalls (TLPI Init Race, False Sharing, EINTR)\n");

    tui_frame_printf(&f, "\n" ANSI_BWHITE " [Member 1 & 3] Self-Healing Cluster, OS Tools & Pure-C Web Dashboard:" ANSI_RESET "\n");
    tui_frame_printf(&f, "   " ANSI_BMAG  "[j]" ANSI_RESET " Flagship App: Self-Healing Job Cluster (sem_jobd + SEM_UNDO) [%s]\n",
                     ipc_backend_short_name(backend));
    tui_frame_printf(&f, "   " ANSI_BMAG  "[p]" ANSI_RESET " Demo 6: Unrelated Processes Resource Pool + Kernel Inspector [%s]\n",
                     ipc_backend_short_name(backend));
    tui_frame_printf(&f, "   " ANSI_BMAG  "[w]" ANSI_RESET " Launch Pure-C Web Visualizer Dashboard (http://127.0.0.1:8787)\n");

    tui_frame_printf(&f, "\n" ANSI_BWHITE " [Member 4] Benchmarks, Kernel Inspection & Quality Verification:" ANSI_RESET "\n");
    tui_frame_printf(&f, "   " ANSI_BGREEN "[9]" ANSI_RESET " Demo 7: 4-Backend Benchmark, Scaling Curves & rusage Profiler\n");
    tui_frame_printf(&f, "   " ANSI_BGREEN "[i]" ANSI_RESET " Inspect Live Linux IPC Semaphores (Kernel semctl + /dev/shm)\n");
    tui_frame_printf(&f, "   " ANSI_BGREEN "[t]" ANSI_RESET " Run Full 20-Test Verification, Stress & Self-Healing Suite\n");
    tui_frame_printf(&f, "   " ANSI_BYELLOW "[b]" ANSI_RESET " Switch Active Backend (Current: " ANSI_BYELLOW "%s" ANSI_RESET ")\n",
                     ipc_backend_name(backend));
    tui_frame_printf(&f, "   " ANSI_BRED "[q]" ANSI_RESET " Quit\n\n");

    tui_frame_flush(&f, false);
    tui_frame_free(&f);
}

int main(void) {
    ipc_backend_t backend = IPC_BACKEND_CUSTOM_FUTEX;
    char line[64];

    for (;;) {
        print_menu(backend);
        printf(ANSI_BOLD "Select option > " ANSI_RESET);
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) break;
        char choice = line[0];
        if (choice == 'q' || choice == 'Q') {
            printf("Goodbye!\n");
            break;
        }

        char cmd[256];
        switch (choice) {
            case '1':
                run_cmd("./bin/demo_race --procs 8 --iters 25000");
                pause_for_user();
                break;
            case '2':
                snprintf(cmd, sizeof(cmd),
                         "./bin/demo_prodcons --producers 2 --consumers 2 --bufsize 8 --items 15 --backend %s",
                         ipc_backend_short_name(backend));
                run_cmd(cmd);
                pause_for_user();
                break;
            case '3':
                snprintf(cmd, sizeof(cmd),
                         "./bin/demo_rw --readers 5 --writers 2 --ops 8 --mode fair --backend %s",
                         ipc_backend_short_name(backend));
                run_cmd(cmd);
                pause_for_user();
                break;
            case '4':
                run_cmd("./bin/demo_sysv_atomic --mode atomic --meals 5");
                pause_for_user();
                break;
            case '5':
                run_cmd("./bin/demo_sysv_atomic --mode deadlock");
                pause_for_user();
                break;
            case '6':
                run_cmd("./bin/demo_sysv_atomic --mode barrier");
                pause_for_user();
                break;
            case '7':
                run_cmd("./bin/demo_crash_undo");
                pause_for_user();
                break;
            case '8':
                snprintf(cmd, sizeof(cmd),
                         "./bin/demo_barber --chairs 3 --customers 12 --backend %s --trace-out traces/barber_trace.json",
                         ipc_backend_short_name(backend));
                run_cmd(cmd);
                pause_for_user();
                break;
            case 'd':
            case 'D':
                snprintf(cmd, sizeof(cmd),
                         "./bin/demo_deadlock_detect --backend %s",
                         ipc_backend_short_name(backend));
                run_cmd(cmd);
                pause_for_user();
                break;
            case 'f':
            case 'F':
                run_cmd("./bin/demo_pitfalls");
                pause_for_user();
                break;
            case 'j':
            case 'J':
                run_job_cluster_showcase(backend);
                pause_for_user();
                break;
            case 'p':
            case 'P':
                run_pool_orchestrated_demo(backend);
                pause_for_user();
                break;
            case 'w':
            case 'W':
                run_cmd("./bin/sem_webd --port 8787");
                pause_for_user();
                break;
            case '9':
                run_cmd("./bin/demo_bench --csv benchmarks/results.csv --scaling-csv benchmarks/scaling.csv");
                pause_for_user();
                break;
            case 'i':
            case 'I':
                run_cmd("./bin/sem_inspect");
                pause_for_user();
                break;
            case 't':
            case 'T':
                run_cmd("./bin/test_suite");
                pause_for_user();
                break;
            case 'b':
            case 'B':
                backend = (ipc_backend_t)((backend + 1) % IPC_BACKEND_COUNT);
                break;
            default:
                break;
        }
    }
    return 0;
}
