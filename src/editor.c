// edit: a small full-screen text editor in the style of nano.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os.h"

#define FILE_MAX 32768

static char *text;              // the whole file, FILE_MAX + 1 bytes
static int len, cur;            // size and cursor, in bytes
static int top, left;           // first visible line and column
static int rows, cols;          // terminal size
static bool changed;
static char status[80];

static int line_start(int pos) {
    while (pos && text[pos - 1] != '\n') pos--;
    return pos;
}

static int line_end(int pos) {
    while (pos < len && text[pos] != '\n') pos++;
    return pos;
}

static int line_number(int pos) {
    int n = 0;
    for (int i = 0; i < pos; i++) n += text[i] == '\n';
    return n;
}

static int next_char(int pos) {
    if (pos < len) do pos++; while (pos < len && is_cont(text[pos]));
    return pos;
}

static int prev_char(int pos) {
    if (pos) do pos--; while (pos && is_cont(text[pos]));
    return pos;
}

// The position in the line starting at 'start' that is 'col' columns in.
static int at_column(int start, int col) {
    while (col-- > 0 && start < len && text[start] != '\n') start = next_char(start);
    return start;
}

static void ask_size(void) {
    rows = 24;
    cols = 80;
    hal_write("\033[999;999H\033[6n", 14);      // the terminal answers with ESC [ rows ; cols R
    int value[2] = {0, 0}, part = -1;
    uint64_t end = hal_now_us() + 300000;
    while (hal_now_us() < end) {
        int c = key_wait(5000);
        if (c == '[') part = 0;
        else if (part >= 0 && c == ';') part = 1;
        else if (part >= 0 && c >= '0' && c <= '9') value[part] = (value[part] * 10 + c - '0') % 1000;
        else if (c == 'R') {
            if (value[0] >= 5 && value[1] >= 20) { rows = value[0]; cols = value[1]; }
            return;
        }
    }
}

static void draw(const char *name) {
    int line = line_number(cur), col = columns(text + line_start(cur), cur - line_start(cur));
    int height = rows - 2;
    char buf[96];
    if (line < top) top = line;
    if (line >= top + height) top = line - height + 1;
    if (col < left) left = col;
    if (col >= left + cols - 1) left = col - cols + 2;

    hal_write("\033[?25l\033[H", 9);
    int pos = 0;
    for (int i = 0; i < top; i++) pos = line_end(pos) + 1;
    for (int i = 0; i < height; i++) {
        if (pos <= len) {
            int from = at_column(pos, left), to = at_column(from, cols - 1);
            while (from < to) {                 // tabs and other control characters take one column
                int n = 0;
                while (from + n < to && ((unsigned char)text[from + n] >= 32 && text[from + n] != 127)) n++;
                if (n) hal_write(text + from, n);
                else hal_write(text[from] == '\t' ? " " : "?", n = 1);
                from += n;
            }
            pos = line_end(pos) + 1;
        } else {
            hal_write("\033[34m~\033[0m", 10);
        }
        hal_write("\033[K\r\n", 5);
    }
    int n = snprintf(buf, sizeof buf, " %.30s%s  line %d ", name, changed ? " *" : "", line + 1);
    hal_write("\033[7m", 4);
    hal_write(buf, n < cols ? n : cols - 1);
    hal_write("\033[K\033[0m\r\n", 9);
    n = snprintf(buf, sizeof buf, "%.79s", *status ? status : "Ctrl+S save   Ctrl+X exit   Ctrl+K delete line");
    hal_write(buf, n < cols ? n : cols - 1);
    n = snprintf(buf, sizeof buf, "\033[K\033[%d;%dH\033[?25h", line - top + 1, col - left + 1);
    hal_write(buf, n);
}

static void remove_bytes(int from, int to) {
    if (from == to) return;
    memmove(text + from, text + to, (size_t)(len - to));
    len -= to - from;
    cur = from;
    changed = true;
}

static void insert(const char *s, int n) {
    if (len + n > FILE_MAX) { snprintf(status, sizeof status, "The file is full (%d bytes)", FILE_MAX); return; }
    memmove(text + cur + n, text + cur, (size_t)(len - cur));
    memcpy(text + cur, s, (size_t)n);
    len += n;
    cur += n;
    changed = true;
}

static bool save(const char *path) {
    bool ok = fs_save(path, text, len);
    if (ok) changed = false;
    snprintf(status, sizeof status, ok ? "Saved %d bytes" : "NOT saved! Is the disk full, or a folder missing?", len);
    return ok;
}

static void edit(const char *path) {
    int want = -1;              // column to return to when moving up and down
    bool redraw = true;
    while (true) {
        int c = key_read(redraw ? 0 : 20000);
        if (c < 0) {            // draw only when no more keys are waiting, so pasting is fast
            if (redraw) draw(path);
            redraw = false;
            if (hal_connected()) continue;
            if (changed) {      // the terminal was closed: keep the work in a separate file
                char spare[PATH_LEN + 8];
                snprintf(spare, sizeof spare, "%s.save", path);
                fs_save(spare, text, len);
            }
            return;
        }
        redraw = true;
        status[0] = 0;
        int start = line_start(cur);
        if (c == KEY_UP || c == KEY_DOWN || c == KEY_PGUP || c == KEY_PGDN) {
            if (want < 0) want = columns(text + start, cur - start);
            for (int n = c == KEY_UP || c == KEY_DOWN ? 1 : rows - 3; n; n--) {
                if (c == KEY_UP || c == KEY_PGUP) {
                    if (start) start = line_start(start - 1);
                } else if (line_end(start) < len) {
                    start = line_end(start) + 1;
                }
            }
            cur = at_column(start, want);
            continue;
        }
        want = -1;
        if (c == KEY_LEFT) cur = prev_char(cur);
        else if (c == KEY_RIGHT) cur = next_char(cur);
        else if (c == KEY_HOME) cur = start;
        else if (c == KEY_END || c == CTRL('E')) cur = line_end(cur);
        else if (c == KEY_DEL) remove_bytes(cur, next_char(cur));
        else if (c == 8 || c == 127) remove_bytes(prev_char(cur), cur);
        else if (c == CTRL('K')) remove_bytes(start, line_end(cur) < len ? line_end(cur) + 1 : len);
        else if (c == '\r' || c == '\n') insert("\n", 1);
        else if (c == '\t') insert("  ", 2);
        else if (c == CTRL('S') || c == CTRL('O')) save(path);
        else if (c == CTRL('X')) {
            if (!changed) return;
            snprintf(status, sizeof status, "Save your changes? y = yes, n = no, any other key = go back");
            draw(path);
            do c = key_read(20000); while (c < 0 && hal_connected());
            status[0] = 0;
            if (c == 'n' || c == 'N') return;
            if ((c == 'y' || c == 'Y') && save(path)) return;
        }
        else if (c >= 32 && c < 256) {
            char ch = (char)c;
            insert(&ch, 1);
        }
    }
}

void cmd_edit(int argc, char **argv) {
    char path[PATH_LEN];
    struct lfs_info info;
    (void)argc;
    if (!hal_connected() || !fs_path(argv[1], path)) return;
    text = NULL;
    len = cur = top = left = 0;
    changed = false;
    status[0] = 0;
    int e = lfs_stat(&lfs, path, &info);
    if (!e && info.type == LFS_TYPE_DIR) { err("%s: is a folder\n", argv[1]); return; }
    if (!e) {
        text = fs_load(path, FILE_MAX, &len);
        if (!text) return;
    } else {
        snprintf(status, sizeof status, "New file. Ctrl+S saves it.");
    }
    char *bigger = realloc(text, FILE_MAX + 1);
    if (!bigger) { free(text); err("out of memory\n"); return; }
    text = bigger;
    screen_busy = true;
    ask_size();
    hal_write("\033[2J", 4);
    edit(path);
    hal_write("\033[2J\033[H", 7);
    screen_busy = false;
    free(text);
}
