#include "tui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool g_in_live_mode = false;

bool tui_is_tty(void) {
    return isatty(STDOUT_FILENO) != 0;
}

static void tui_atexit_restore(void) {
    if (g_in_live_mode) {
        const char *seq = "\033[?25h" ANSI_RESET "\n";
        ssize_t unused = write(STDOUT_FILENO, seq, strlen(seq));
        (void)unused;
        g_in_live_mode = false;
    }
}

void tui_enter_live(void) {
    if (!tui_is_tty() || g_in_live_mode) return;
    static bool registered = false;
    if (!registered) {
        atexit(tui_atexit_restore);
        registered = true;
    }
    const char *seq = "\033[?25l\033[2J\033[H";
    ssize_t unused = write(STDOUT_FILENO, seq, strlen(seq));
    (void)unused;
    g_in_live_mode = true;
}

void tui_exit_live(void) {
    if (!g_in_live_mode) return;
    const char *seq = "\033[?25h" ANSI_RESET "\n";
    ssize_t unused = write(STDOUT_FILENO, seq, strlen(seq));
    (void)unused;
    g_in_live_mode = false;
}

int tui_frame_init(tui_frame_t *f, size_t initial_cap) {
    if (!f) return -1;
    if (initial_cap < 4096) initial_cap = 4096;
    f->buf = malloc(initial_cap);
    if (!f->buf) return -1;
    f->len = 0;
    f->cap = initial_cap;
    f->buf[0] = '\0';
    return 0;
}

void tui_frame_reset(tui_frame_t *f) {
    if (!f || !f->buf) return;
    f->len = 0;
    f->buf[0] = '\0';
}

void tui_frame_free(tui_frame_t *f) {
    if (!f) return;
    free(f->buf);
    f->buf = NULL;
    f->len = 0;
    f->cap = 0;
}

void tui_frame_printf(tui_frame_t *f, const char *fmt, ...) {
    if (!f || !f->buf) return;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);

    size_t avail = f->cap - f->len;
    int needed = vsnprintf(f->buf + f->len, avail, fmt, ap);
    va_end(ap);

    if (needed < 0) {
        va_end(ap2);
        return;
    }
    if ((size_t)needed >= avail) {
        size_t new_cap = f->cap * 2;
        while (new_cap <= f->len + (size_t)needed + 1) {
            new_cap *= 2;
        }
        char *nbuf = realloc(f->buf, new_cap);
        if (!nbuf) {
            va_end(ap2);
            return;
        }
        f->buf = nbuf;
        f->cap = new_cap;
        vsnprintf(f->buf + f->len, f->cap - f->len, fmt, ap2);
    }
    va_end(ap2);
    f->len += (size_t)needed;
}

void tui_frame_flush(const tui_frame_t *f, bool clear_home) {
    if (!f || !f->buf) return;
    if (clear_home && tui_is_tty()) {
        const char *home = "\033[H";
        ssize_t unused = write(STDOUT_FILENO, home, strlen(home));
        (void)unused;
    }
    size_t written = 0;
    while (written < f->len) {
        ssize_t n = write(STDOUT_FILENO, f->buf + written, f->len - written);
        if (n <= 0) break;
        written += (size_t)n;
    }
    if (clear_home && tui_is_tty()) {
        const char *clr = "\033[J";
        ssize_t unused = write(STDOUT_FILENO, clr, strlen(clr));
        (void)unused;
    }
}

static int utf8_cols(const char *s) {
    int cols = 0;
    if (!s) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        /* Count UTF-8 leading bytes (not 10xxxxxx continuation bytes) */
        if ((*p & 0xC0U) != 0x80U) {
            cols++;
        }
    }
    return cols;
}

static void append_padded_utf8(tui_frame_t *f, const char *s, int width) {
    if (!s) s = "";
    int cols = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && cols < width) {
        size_t clen = 1;
        if ((*p & 0xE0U) == 0xC0U) clen = 2;
        else if ((*p & 0xF0U) == 0xE0U) clen = 3;
        else if ((*p & 0xF8U) == 0xF0U) clen = 4;
        tui_frame_printf(f, "%.*s", (int)clen, (const char *)p);
        p += clen;
        cols++;
    }
    while (cols < width) {
        tui_frame_printf(f, " ");
        cols++;
    }
    (void)utf8_cols;
}

void tui_append_banner(tui_frame_t *f, const char *title, const char *subtitle, int width) {
    if (width < 40) width = 76;
    tui_frame_printf(f, ANSI_BCYAN "╔");
    for (int i = 0; i < width - 2; i++) tui_frame_printf(f, "═");
    tui_frame_printf(f, "╗\n" ANSI_RESET);

    int inner = width - 4;
    tui_frame_printf(f, ANSI_BCYAN "║ " ANSI_BWHITE);
    append_padded_utf8(f, title, inner);
    tui_frame_printf(f, ANSI_BCYAN " ║\n" ANSI_RESET);

    if (subtitle && subtitle[0] != '\0') {
        tui_frame_printf(f, ANSI_BCYAN "║ " ANSI_DIM);
        append_padded_utf8(f, subtitle, inner);
        tui_frame_printf(f, ANSI_RESET ANSI_BCYAN " ║\n" ANSI_RESET);
    }

    tui_frame_printf(f, ANSI_BCYAN "╚");
    for (int i = 0; i < width - 2; i++) tui_frame_printf(f, "═");
    tui_frame_printf(f, "╝\n" ANSI_RESET);
}

void tui_append_rule(tui_frame_t *f, int width) {
    if (width < 20) width = 76;
    tui_frame_printf(f, ANSI_DIM);
    for (int i = 0; i < width; i++) tui_frame_printf(f, "─");
    tui_frame_printf(f, "\n" ANSI_RESET);
}

void tui_append_bar(tui_frame_t *f, int current, int max_val, int bar_width, const char *color) {
    if (max_val <= 0) max_val = 1;
    if (current < 0) current = 0;
    if (current > max_val) current = max_val;
    int filled = (current * bar_width) / max_val;
    tui_frame_printf(f, "[%s", color ? color : ANSI_GREEN);
    for (int i = 0; i < filled; i++) tui_frame_printf(f, "█");
    tui_frame_printf(f, ANSI_DIM);
    for (int i = filled; i < bar_width; i++) tui_frame_printf(f, "░");
    tui_frame_printf(f, ANSI_RESET "]");
}
