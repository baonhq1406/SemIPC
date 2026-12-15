#ifndef SEM_IPC_TUI_H
#define SEM_IPC_TUI_H

#include <stdbool.h>
#include <stddef.h>

/* ANSI Color Codes */
#define ANSI_RESET   "\033[0m"
#define ANSI_BOLD    "\033[1m"
#define ANSI_DIM     "\033[2m"
#define ANSI_RED     "\033[31m"
#define ANSI_GREEN   "\033[32m"
#define ANSI_YELLOW  "\033[33m"
#define ANSI_BLUE    "\033[34m"
#define ANSI_MAGENTA "\033[35m"
#define ANSI_CYAN    "\033[36m"
#define ANSI_WHITE   "\033[37m"

#define ANSI_BRED    "\033[1;31m"
#define ANSI_BGREEN  "\033[1;32m"
#define ANSI_BYELLOW "\033[1;33m"
#define ANSI_BBLUE   "\033[1;34m"
#define ANSI_BMAG    "\033[1;35m"
#define ANSI_BCYAN   "\033[1;36m"
#define ANSI_BWHITE  "\033[1;37m"

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} tui_frame_t;

bool tui_is_tty(void);
void tui_enter_live(void);
void tui_exit_live(void);

int tui_frame_init(tui_frame_t *f, size_t initial_cap);
void tui_frame_reset(tui_frame_t *f);
void tui_frame_free(tui_frame_t *f);
void tui_frame_printf(tui_frame_t *f, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void tui_frame_flush(const tui_frame_t *f, bool clear_home);

/* Reusable visual components */
void tui_append_banner(tui_frame_t *f, const char *title, const char *subtitle, int width);
void tui_append_rule(tui_frame_t *f, int width);
void tui_append_bar(tui_frame_t *f, int current, int max_val, int bar_width, const char *color);

#endif /* SEM_IPC_TUI_H */
