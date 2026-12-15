CC      := gcc
AR      := ar
CFLAGS  := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror \
           -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wformat=2 \
           -O2 -g -Iinclude
LDFLAGS := -pthread -lrt

CORE_SRCS := \
	src/core/common.c \
	src/core/futex_sem.c \
	src/core/sysv_sem.c \
	src/core/posix_sem.c \
	src/core/ipc_sem.c \
	src/core/sem_primitives.c \
	src/core/sem_deadlock.c \
	src/core/ipc_trace.c \
	src/core/tui.c

CORE_OBJS := $(patsubst src/core/%.c,build/%.o,$(CORE_SRCS))
CORE_LIB  := build/libsemipc.a

DEMOS := \
	bin/demo_race \
	bin/demo_prodcons \
	bin/demo_rw \
	bin/demo_sysv_atomic \
	bin/demo_crash_undo \
	bin/demo_barber \
	bin/demo_deadlock_detect \
	bin/demo_pitfalls \
	bin/demo_bench

APPS := \
	bin/sem_jobd \
	bin/sem_jobctl

TOOLS := \
	bin/sem_pool \
	bin/sem_inspect \
	bin/sem_webd \
	bin/sem_ipc_studio

TESTS := \
	bin/test_suite

.PHONY: all clean clean-ipc test asan bench charts web run syscall-audit help

all: $(CORE_LIB) $(DEMOS) $(APPS) $(TOOLS) $(TESTS)

build:
	@mkdir -p build

bin:
	@mkdir -p bin

build/%.o: src/core/%.c include/*.h | build
	$(CC) $(CFLAGS) -c $< -o $@

$(CORE_LIB): $(CORE_OBJS)
	$(AR) rcs $@ $^

bin/demo_%: src/demos/demo_%.c $(CORE_LIB) | bin
	$(CC) $(CFLAGS) $< $(CORE_LIB) -o $@ $(LDFLAGS)

bin/sem_job%: src/apps/sem_job%.c $(CORE_LIB) | bin
	$(CC) $(CFLAGS) $< $(CORE_LIB) -o $@ $(LDFLAGS)

bin/sem_%: src/tools/sem_%.c $(CORE_LIB) | bin
	$(CC) $(CFLAGS) $< $(CORE_LIB) -o $@ $(LDFLAGS)

bin/test_suite: tests/test_suite.c $(CORE_LIB) | bin
	$(CC) $(CFLAGS) $< $(CORE_LIB) -o $@ $(LDFLAGS)

run: all
	./bin/sem_ipc_studio

PORT    ?= 8787
web: all
	./bin/sem_webd --port $(PORT)

test: all
	./bin/test_suite

asan: all
	@echo ">>> Compiling & running test_suite under AddressSanitizer + UBSan + LeakSanitizer..."
	$(CC) -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
		-Iinclude tests/test_suite.c $(CORE_SRCS) -o build/test_suite_asan $(LDFLAGS)
	ASAN_OPTIONS=detect_leaks=1 ./build/test_suite_asan
	@rm -f build/test_suite_asan

bench: all
	@mkdir -p benchmarks
	./bin/demo_bench --csv benchmarks/results.csv --scaling-csv benchmarks/scaling.csv

charts: bench
	python3 scripts/plot_benchmarks.py benchmarks/results.csv benchmarks/ benchmarks/scaling.csv

syscall-audit: all
	bash scripts/syscall_audit.sh

clean-ipc:
	@rm -f /dev/shm/sem.ltht_* /dev/shm/ltht_* /tmp/ltht_sem_ipc_*.ftok 2>/dev/null || true
	@echo "Cleaned leftover /dev/shm and ftok files with ltht_ prefix."

clean: clean-ipc
	rm -rf build/* bin/*

help:
	@echo "Semaphores in IPC v3.0 — 4-Member Capstone Build Targets:"
	@echo "  make all           - Build libsemipc, 10 demos, Job Cluster apps, Web server, tools & tests"
	@echo "  make run           - Launch interactive Terminal Demo Studio (sem_ipc_studio)"
	@echo "  make web           - Launch Pure-C Web Visualizer Dashboard (http://127.0.0.1:8787, override PORT=)"
	@echo "  make test          - Run 20-test automated unit, stress, self-healing & leak suite"
	@echo "  make asan          - Run AddressSanitizer + UBSan + LeakSanitizer memory audit"
	@echo "  make bench         - Run 4-backend benchmark & contention scaling profiler"
	@echo "  make charts        - Run benchmarks and generate 4 high-DPI matplotlib PNG charts"
	@echo "  make syscall-audit - Prove 0-syscall futex fast-path vs SysV semop via strace"
	@echo "  make clean-ipc     - Clean leftover project IPC artifacts in /dev/shm"
	@echo "  make clean         - Clean compiled binaries and leftover IPC objects"
