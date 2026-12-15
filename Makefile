# Strict POSIX Makefile — works identically under NetBSD make (bmake) and GNU make
CC       = cc
AR       = ar
CFLAGS   = -std=c11 -D_GNU_SOURCE -D_NETBSD_SOURCE -Wall -Wextra -Werror \
           -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
           -Wcast-qual -Wformat=2 -Wwrite-strings -Wundef -Wconversion \
           -O2 -g -Iinclude
LDFLAGS  = -pthread -lrt

BUILD_DIR = build
BIN_DIR   = bin
LIB       = $(BUILD_DIR)/libsemipc.a

CORE_OBJS = $(BUILD_DIR)/common.o \
            $(BUILD_DIR)/sysv_sem.o \
            $(BUILD_DIR)/posix_sem.o \
            $(BUILD_DIR)/ipc_sem.o

DEMOS = $(BIN_DIR)/demo_race \
        $(BIN_DIR)/demo_prodcons \
        $(BIN_DIR)/demo_rw \
        $(BIN_DIR)/demo_sysv_atomic \
        $(BIN_DIR)/demo_barber \
        $(BIN_DIR)/demo_crash_undo \
        $(BIN_DIR)/demo_bench

TEST_BIN = $(BIN_DIR)/test_suite

.PHONY: all dirs test bench charts clean clean-ipc \
        demo-race demo-prodcons demo-rw demo-dining demo-barber demo-crash

all: dirs $(LIB) $(DEMOS) $(TEST_BIN)

dirs:
	@mkdir -p $(BUILD_DIR) $(BIN_DIR) benchmarks

$(BUILD_DIR)/common.o: src/core/common.c include/common.h
	$(CC) $(CFLAGS) -c src/core/common.c -o $@

$(BUILD_DIR)/sysv_sem.o: src/core/sysv_sem.c include/sysv_sem.h include/common.h
	$(CC) $(CFLAGS) -c src/core/sysv_sem.c -o $@

$(BUILD_DIR)/posix_sem.o: src/core/posix_sem.c include/posix_sem.h include/common.h
	$(CC) $(CFLAGS) -c src/core/posix_sem.c -o $@

$(BUILD_DIR)/ipc_sem.o: src/core/ipc_sem.c include/ipc_sem.h include/sysv_sem.h include/posix_sem.h include/common.h
	$(CC) $(CFLAGS) -c src/core/ipc_sem.c -o $@

$(LIB): $(CORE_OBJS)
	$(AR) rcs $@ $(CORE_OBJS)

$(BIN_DIR)/demo_race: src/demos/demo_race.c $(LIB)
	$(CC) $(CFLAGS) src/demos/demo_race.c $(LIB) -o $@ $(LDFLAGS)

$(BIN_DIR)/demo_prodcons: src/demos/demo_prodcons.c $(LIB)
	$(CC) $(CFLAGS) src/demos/demo_prodcons.c $(LIB) -o $@ $(LDFLAGS)

$(BIN_DIR)/demo_rw: src/demos/demo_rw.c $(LIB)
	$(CC) $(CFLAGS) src/demos/demo_rw.c $(LIB) -o $@ $(LDFLAGS)

$(BIN_DIR)/demo_sysv_atomic: src/demos/demo_sysv_atomic.c $(LIB)
	$(CC) $(CFLAGS) src/demos/demo_sysv_atomic.c $(LIB) -o $@ $(LDFLAGS)

$(BIN_DIR)/demo_barber: src/demos/demo_barber.c $(LIB)
	$(CC) $(CFLAGS) src/demos/demo_barber.c $(LIB) -o $@ $(LDFLAGS)

$(BIN_DIR)/demo_crash_undo: src/demos/demo_crash_undo.c $(LIB)
	$(CC) $(CFLAGS) src/demos/demo_crash_undo.c $(LIB) -o $@ $(LDFLAGS)

$(BIN_DIR)/demo_bench: src/demos/demo_bench.c $(LIB)
	$(CC) $(CFLAGS) src/demos/demo_bench.c $(LIB) -o $@ $(LDFLAGS)

$(TEST_BIN): tests/test_suite.c $(LIB)
	$(CC) $(CFLAGS) tests/test_suite.c $(LIB) -o $@ $(LDFLAGS)

test: all
	./$(TEST_BIN)

bench: all
	./$(BIN_DIR)/demo_bench --fast \
		--csv benchmarks/netbsd_results.csv \
		--scaling-csv benchmarks/netbsd_scaling.csv

charts:
	python3 scripts/plot_benchmarks.py \
		--csv benchmarks/netbsd_results.csv \
		--scaling-csv benchmarks/netbsd_scaling.csv \
		--out-dir benchmarks

demo-race: all
	./$(BIN_DIR)/demo_race

demo-prodcons: all
	./$(BIN_DIR)/demo_prodcons --verbose --items 6

demo-rw: all
	./$(BIN_DIR)/demo_rw

demo-dining: all
	./$(BIN_DIR)/demo_sysv_atomic

demo-barber: all
	./$(BIN_DIR)/demo_barber

demo-crash: all
	./$(BIN_DIR)/demo_crash_undo

clean-ipc:
	@rm -f /dev/shm/ltht_* /dev/shm/sem.ltht_* /var/shm/.shmobj_ltht_* /tmp/ltht_sem_ipc_*.ftok 2>/dev/null || true
	@echo "Cleaned leftover IPC objects."

clean: clean-ipc
	rm -rf $(BUILD_DIR) $(BIN_DIR)
