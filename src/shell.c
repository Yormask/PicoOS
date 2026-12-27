// The command line: reading keys, running commands, scripts and background jobs.
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os.h"

#define HISTORY 16
#define MAX_JOBS 10
#define MAX_DEPTH 8
#define SCRIPT_MAX 16384

static const group_t *const GROUPS[] = {&SHELL_GROUP, &CLOCK_GROUP, &FILE_GROUP, &PIN_GROUP,
#if WIRELESS
    &RADIO_GROUP,
#endif
};
#define NGROUPS ((int)(sizeof GROUPS / sizeof GROUPS[0]))

bool screen_busy;
static bool interrupted;        // Ctrl+C was pressed
static enum { KEYBOARD, JOB, PHONE } who;     // who started the running command?
static bool in_boot;
static int depth;               // run_line inside run_line: scripts, repeat, if

static struct {
    bool used;
    enum { EVERY, DAILY, ONCE } kind;
    uint32_t ms;                // EVERY: how often
    uint64_t next;
    int minute;                 // DAILY and ONCE: minutes after midnight
    int64_t seen, done;         // local time of the last look, and of the last run
    char cmd[LINE_LEN];
} jobs[MAX_JOBS];

// ---------------------------------------------------------------- output

static lfs_file_t *redirect;    // where '>' sends the output, NULL = screen
static int redirect_error;
static bool at_prompt, job_printed;

bool redirected(void) { return redirect != NULL; }

static void screen_write(const char *s, int len) {
#if WIRELESS
    if (who == PHONE) { bt_write(s, len); return; }
#endif
    if (who == JOB) {
        if (screen_busy) return;
        if (at_prompt && !job_printed) hal_write("\r\033[K", 4);    // move the prompt out of the way
        job_printed = true;
    }
    hal_write(s, len);
}

void out_write(const char *s, int len) {
    if (!redirect) {
        screen_write(s, len);
    } else if (!redirect_error) {
        lfs_ssize_t n = lfs_file_write(&lfs, redirect, s, (lfs_size_t)len);
        if (n < 0) redirect_error = (int)n;
    }
}

static int format(char *buf, int size, const char *fmt, va_list ap) {
    int n = vsnprintf(buf, (size_t)size, fmt, ap);
    return n < 0 ? 0 : n >= size ? size - 1 : n;
}

void out(const char *fmt, ...) {
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    out_write(buf, format(buf, sizeof buf, fmt, ap));
    va_end(ap);
}

void say(const char *fmt, ...) {
    if (who == JOB || in_boot || depth > 1) return;
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    screen_write(buf, format(buf, sizeof buf, fmt, ap));
    va_end(ap);
}

void err(const char *fmt, ...) {
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    screen_write(buf, format(buf, sizeof buf, fmt, ap));
    va_end(ap);
}

static char notices[320];

void notice(const char *fmt, ...) {
    size_t n = strlen(notices);
    if (sizeof notices - n < 120) n = 0;        // nobody is looking: keep the newest
    va_list ap;
    va_start(ap, fmt);
    format(notices + n, (int)(sizeof notices - n), fmt, ap);
    va_end(ap);
}

bool at_keyboard(void) { return who == KEYBOARD && !in_boot && hal_connected(); }

int columns(const char *s, int len) {
    int n = 0;
    for (int i = 0; i < len; i++) n += !is_cont(s[i]);
    return n;
}

// ---------------------------------------------------------------- keys

static char ahead[1024];         // keys typed while a command was busy
static int ahead_len;

static void run_jobs(void);
static void refresh(void);

static void background(void) {
    hal_background();
    if (who == KEYBOARD) run_jobs();
    if (*notices && !screen_busy && hal_connected()) {
        if (at_prompt) hal_write("\r\033[K", 4);
        hal_write(notices, (int)strlen(notices));
        notices[0] = 0;
        if (at_prompt) refresh();
    }
}

int key_wait(uint32_t us) {
    background();
    if (ahead_len) {
        int c = (unsigned char)ahead[0];
        memmove(ahead, ahead + 1, (size_t)--ahead_len);
        return c;
    }
    return hal_getchar(us);
}

static void look_for_ctrl_c(uint32_t us) {
    int c = hal_getchar(us);
    while (c >= 0) {
        if (c == CTRL('C')) {
            interrupted = true;
            ahead_len = 0;
        } else if (ahead_len < (int)sizeof ahead) {
            ahead[ahead_len++] = (char)c;
        }
        c = hal_getchar(0);
    }
}

bool stopped(void) {
    look_for_ctrl_c(0);
#if WIRELESS
    if (who == PHONE && bt_stop()) interrupted = true;
#endif
    return interrupted;
}

bool pause_ms(uint32_t ms) {
    uint64_t end = hal_now_us() + (uint64_t)ms * 1000;
    while (!stopped()) {
        background();
        uint64_t now = hal_now_us();
        if (now >= end) return !interrupted;
        look_for_ctrl_c(end - now < 1000 ? (uint32_t)(end - now) : 1000);
    }
    return false;
}

int key_read(uint32_t us) {
    int c = key_wait(us);
    if (c != 27) return c;
    c = key_wait(50000);
    if (c != '[' && c != 'O') return 27;
    int number = 0;
    while (true) {
        c = key_wait(50000);
        if (c < 0) return 27;
        if (c >= '0' && c <= '9') number = (number * 10 + c - '0') % 1000;
        else if (c == ';') number = 0;
        else break;
    }
    switch (c) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        case '~':
            if (number == 1 || number == 7) return KEY_HOME;
            if (number == 4 || number == 8) return KEY_END;
            if (number == 3) return KEY_DEL;
            if (number == 5) return KEY_PGUP;
            if (number == 6) return KEY_PGDN;
    }
    return 27;
}

// ---------------------------------------------------------------- running a line

bool parse_int(const char *s, int *result) {
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end || v < -1000000 || v > 100000000) return false;
    *result = (int)v;
    return true;
}

static const command_t *find_command(const char *name) {
    for (int g = 0; g < NGROUPS; g++)
        for (int i = 0; i < GROUPS[g]->count; i++)
            if (!strcmp(GROUPS[g]->cmds[i].name, name)) return &GROUPS[g]->cmds[i];
    return NULL;
}

// Cuts a command into words, in place. Understands "quotes", # comments and > file.
static int split(char *s, char **argv, char **file, bool *append) {
    int argc = 0;
    bool want_file = false;
    char *w = s;
    *file = NULL;
    while (true) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == '#') break;
        if (*s == '>') {
            if (want_file || *file) { err("only one > per command\n"); return -1; }
            *append = s[1] == '>';
            s += *append ? 2 : 1;
            want_file = true;
            continue;
        }
        char *word = w;
        char quote = 0;
        while (*s && (quote || (*s != ' ' && *s != '\t' && *s != '>'))) {
            if (quote ? *s == quote : (*s == '"' || *s == '\'')) quote = quote ? 0 : *s;
            else *w++ = *s;
            s++;
        }
        if (quote) { err("missing closing %c\n", quote); return -1; }
        char next = *s;             // *w may be the same byte as *s
        *w++ = 0;
        if (want_file) { *file = word; want_file = false; }
        else if (argc < MAX_ARGS) argv[argc++] = word;
        else { err("too many words\n"); return -1; }
        if (next == '>') {          // "echo hi>file": the > may have been overwritten
            if (*file) { err("only one > per command\n"); return -1; }
            *append = s[1] == '>';
            s += *append ? 2 : 1;
            want_file = true;
        } else if (next) {
            s++;
        }
    }
    if (want_file) { err("> needs a file name\n"); return -1; }
    return argc;
}

// For 'every', 'repeat' and 'if': the first words, then the rest of the line untouched.
static int split_raw(char *s, char **argv, int words) {
    int argc = 0;
    while (true) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) return argc;
        argv[argc++] = s;
        if (argc > words + 1) break;       // +1 for the command itself
        while (*s && *s != ' ' && *s != '\t') s++;
        if (*s) *s++ = 0;
    }
    size_t len = strlen(s);
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t')) s[--len] = 0;
    // repeat 3 "led on; led off"  ->  drop the quotes around the whole command
    if (len > 1 && (*s == '"' || *s == '\'') && strchr(s + 1, *s) == s + len - 1) {
        s[len - 1] = 0;
        argv[argc - 1] = s + 1;
    }
    return argc;
}

static void run_command(char *s) {
    char *argv[MAX_ARGS + 1], *file = NULL;
    char name[16];
    bool append = false;
    int argc;

    while (*s == ' ' || *s == '\t') s++;
    size_t n = strcspn(s, " \t>#");
    snprintf(name, sizeof name, "%.*s", (int)(n < sizeof name ? n : sizeof name - 1), s);
    const command_t *cmd = find_command(name);
    if (cmd && cmd->raw && n < sizeof name) argc = split_raw(s, argv, cmd->raw);
    else argc = split(s, argv, &file, &append);
    if (argc < 0) return;
    if (!argc) {
        if (file) err("nothing to write. Try: echo hello > %s\n", file);
        return;
    }
    cmd = find_command(argv[0]);
    if (!cmd) { err("%s: command not found. Type 'help'.\n", argv[0]); return; }
    if (argc - 1 < cmd->min_args) { err("usage: %s\n", cmd->usage); return; }
    const char *place = who == JOB && (cmd->flags & NO_JOB) ? "in a background job"
                      : who == PHONE && (cmd->flags & NO_PHONE) ? "from the phone"
                      : in_boot && (cmd->flags & NO_BOOT) ? "in boot.sh" : NULL;
    if (place) { err("%s: not allowed %s\n", argv[0], place); return; }
    if (!file) { cmd->run(argc, argv); return; }

    char path[PATH_LEN];
    lfs_file_t f;
    if (!fs_path(file, path)) return;
    int e = lfs_file_open(&lfs, &f, path, LFS_O_WRONLY | LFS_O_CREAT | (append ? LFS_O_APPEND : LFS_O_TRUNC));
    if (e) { err("%s: %s\n", file, fs_error(e)); return; }
    lfs_file_t *old = redirect;
    int old_error = redirect_error;
    redirect = &f;
    redirect_error = 0;
    cmd->run(argc, argv);
    e = redirect_error;
    redirect = old;
    redirect_error = old_error;
    int closed = lfs_file_close(&lfs, &f);
    if (e || closed) err("%s: %s\n", file, fs_error(e ? e : closed));
}

// Runs "a; b; c". The text is copied, so it may be anything.
void run_line(const char *text) {
    char line[LINE_LEN];
    if (strlen(text) >= sizeof line) { err("line too long (%d characters at most)\n", LINE_LEN - 1); return; }
    if (depth >= MAX_DEPTH) { err("too many scripts inside each other\n"); interrupted = true; return; }
    strcpy(line, text);
    depth++;
    char *start = line, quote = 0;
    for (char *p = line; ; p++) {
        bool comment = !quote && *p == '#' && (p == line || strchr(" \t;", p[-1]) || p == start);
        if (comment) *p = 0;
        if (!*p || (*p == ';' && !quote)) {
            bool last = !*p;
            *p = 0;
            run_command(start);
            if (last || interrupted) break;
            start = p + 1;
        } else if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        }
    }
    depth--;
}

// ---------------------------------------------------------------- background jobs

// Runs a line that did not come from the keyboard. It may interrupt a command that
// is waiting, so that command's state is kept. Returns true if it was stopped.
static bool run_aside(const char *cmd, int from) {
    lfs_file_t *old = redirect;
    int old_error = redirect_error, old_depth = depth;
    bool old_boot = in_boot, old_interrupted = interrupted && !at_prompt;
    redirect = NULL;
    depth = 0;
    in_boot = false;
    interrupted = false;
    who = from;
    job_printed = false;
    run_line(cmd);
    bool was_stopped = interrupted;
    if (was_stopped && from == JOB) err("^C job stopped\n");
    who = KEYBOARD;
    redirect = old;
    redirect_error = old_error;
    depth = old_depth;
    in_boot = old_boot;
    // Ctrl+C on the keyboard stops everything, 'stop' on the phone only its own command.
    interrupted = old_interrupted || (was_stopped && from == JOB);
    if (at_prompt && job_printed) refresh();
    return was_stopped;
}

// Has the time of a DAILY or ONCE job just passed? Works on wall clock time, so it also
// does the right thing when summer time starts (a skipped time runs right after the
// jump) and ends (a time that comes twice runs once).
static bool is_due(int i) {
    if (!clock_is_set()) return false;
    int64_t now = clock_local(), before = jobs[i].seen;
    jobs[i].seen = now;
    int64_t due = now - now % 86400 + jobs[i].minute * 60;
    if (due > now) due -= 86400;
    // Not after the clock was set by hours, only if we really got here.
    if (!before || before >= due || now - before > 7200 || due == jobs[i].done) return false;
    jobs[i].done = due;
    return true;
}

static void run_jobs(void) {
#if WIRELESS
    char text[LINE_LEN];
    if (bt_next_command(text, sizeof text)) {
        run_aside(text, PHONE);
        bt_done();
    }
#endif
    for (int i = 0; i < MAX_JOBS; i++) {
        uint64_t now = hal_now_us();
        if (!jobs[i].used) continue;
        if (jobs[i].kind == EVERY) {
            if (now < jobs[i].next) continue;
            jobs[i].next += (uint64_t)jobs[i].ms * 1000;
            if (jobs[i].next <= now) jobs[i].next = now + (uint64_t)jobs[i].ms * 1000;
        } else if (!is_due(i)) {
            continue;
        }
        if (jobs[i].kind == ONCE) jobs[i].used = false;
        if (run_aside(jobs[i].cmd, JOB)) jobs[i].used = false;
    }
}

static int new_job(const char *cmd) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (jobs[i].used) continue;
        jobs[i].used = true;
        snprintf(jobs[i].cmd, sizeof jobs[i].cmd, "%s", cmd);
        return i;
    }
    err("%d jobs is the maximum. 'kill' one first.\n", MAX_JOBS);
    return -1;
}

static void cmd_every(int argc, char **argv) {
    int ms;
    if (argc < 3 || !parse_int(argv[1], &ms) || ms < 10) {
        err("usage: every MS COMMAND   at least 10 ms\n");
        return;
    }
    int i = new_job(argv[2]);
    if (i < 0) return;
    jobs[i].kind = EVERY;
    jobs[i].ms = (uint32_t)ms;
    jobs[i].next = hal_now_us();
    say("job %d started. 'kill %d' stops it.\n", i + 1, i + 1);
}

// at 18:00 led on, daily 18:00 led on
static void cmd_at(int argc, char **argv) {
    int h, m;
    char extra;
    bool daily = !strcmp(argv[0], "daily");
    if (argc < 3 || sscanf(argv[1], "%d:%d%c", &h, &m, &extra) != 2 || h < 0 || h > 23 || m < 0 || m > 59) {
        err("usage: %s HH:MM COMMAND   for example: %s 18:00 led on\n", argv[0], argv[0]);
        return;
    }
    int i = new_job(argv[2]);
    if (i < 0) return;
    jobs[i].kind = daily ? DAILY : ONCE;
    jobs[i].minute = h * 60 + m;
    jobs[i].seen = clock_is_set() ? clock_local() : 0;
    jobs[i].done = 0;
    if (!clock_is_set()) say("job %d waits until the clock is set, see 'date'\n", i + 1);
    else say("job %d runs %s at %02d:%02d\n", i + 1, daily ? "every day"
             : jobs[i].seen % 86400 < jobs[i].minute * 60 ? "today" : "tomorrow", h, m);
}

static void cmd_jobs(int argc, char **argv) {
    (void)argc; (void)argv;
    int n = 0;
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].used) continue;
        if (jobs[i].kind == EVERY) out("%d  every %lu ms  %s\n", i + 1, (unsigned long)jobs[i].ms, jobs[i].cmd);
        else out("%d  %s %02d:%02d  %s\n", i + 1, jobs[i].kind == DAILY ? "daily" : "at", jobs[i].minute / 60, jobs[i].minute % 60, jobs[i].cmd);
        n++;
    }
    if (!n) out("No background jobs. Try: every 500 led toggle\n");
}

static void cmd_kill(int argc, char **argv) {
    (void)argc;
    int id;
    if (!strcmp(argv[1], "all")) {
        for (int i = 0; i < MAX_JOBS; i++) jobs[i].used = false;
        say("all jobs stopped\n");
    } else if (!parse_int(argv[1], &id) || id < 1 || id > MAX_JOBS || !jobs[id - 1].used) {
        err("%s: no such job. 'jobs' lists them.\n", argv[1]);
    } else {
        jobs[id - 1].used = false;
        say("job %d stopped\n", id);
    }
}

// ---------------------------------------------------------------- small commands

static void cmd_help(int argc, char **argv) {
    if (argc > 1) {
        const command_t *c = find_command(argv[1]);
        if (c) out("%s\n  %s\n", c->usage, c->help);
        else err("%s: no such command\n", argv[1]);
        return;
    }
    for (int g = 0; g < NGROUPS; g++) {
        out("%s\n", GROUPS[g]->title);
        for (int i = 0; i < GROUPS[g]->count; i++)
            out("  %-22s %s\n", GROUPS[g]->cmds[i].usage, GROUPS[g]->cmds[i].help);
    }
    out("Also: 'command > file' saves the output, '>>' adds to it, ';' separates commands,\n"
        "Tab completes, Up repeats, Ctrl+C stops. Pins are GP numbers: 15 means GP15.\n");
}

static void cmd_echo(int argc, char **argv) {
    for (int i = 1; i < argc; i++) out("%s%s", i > 1 ? " " : "", argv[i]);
    out("\n");
}

static void cmd_sleep(int argc, char **argv) {
    int ms;
    (void)argc;
    if (!parse_int(argv[1], &ms) || ms < 0) err("usage: sleep MS   1000 is one second\n");
    else pause_ms((uint32_t)ms);
}

static void cmd_repeat(int argc, char **argv) {
    int n;
    (void)argc;
    if (!parse_int(argv[1], &n) || n < 0) { err("usage: repeat N COMMAND   0 = until Ctrl+C\n"); return; }
    for (int i = 0; (!n || i < n) && !stopped(); i++) {
        run_line(argv[2]);
        hal_background();
    }
}

static void cmd_sh(int argc, char **argv) {
    char path[PATH_LEN];
    int len;
    (void)argc;
    if (!fs_path(argv[1], path)) return;
    char *text = fs_load(path, SCRIPT_MAX, &len);   // in memory, so the script may even delete itself
    if (!text) return;
    for (char *line = text; line && !stopped(); ) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        size_t n = strlen(line);
        if (n && line[n - 1] == '\r') line[n - 1] = 0;
        run_line(line);
        line = end ? end + 1 : NULL;
    }
    free(text);
}

// calc: + - * / % ^ and brackets
static const char *calc_at, *calc_error;
static int calc_depth;

static double calc_sum(void);

static double calc_value(void) {
    while (*calc_at == ' ') calc_at++;
    if (*calc_at == '-' || *calc_at == '+' || *calc_at == '(') {
        if (++calc_depth > 20) { calc_error = "too many brackets"; return 0; }
        char c = *calc_at++;
        double v;
        if (c == '(') {
            v = calc_sum();
            if (*calc_at == ')') calc_at++;
            else if (!calc_error) calc_error = "missing )";
        } else {
            v = calc_value();
            if (c == '-') v = -v;
        }
        calc_depth--;
        while (*calc_at == ' ') calc_at++;
        return v;
    }
    if (!isdigit((unsigned char)*calc_at) && *calc_at != '.') {
        if (!calc_error) calc_error = "I expected a number";
        return 0;
    }
    char *end;
    double v = strtod(calc_at, &end);
    if (end == calc_at) { calc_error = "I expected a number"; return 0; }
    calc_at = end;
    while (*calc_at == ' ') calc_at++;
    return v;
}

static double calc_power(void) {
    bool minus = false;
    while (*calc_at == ' ') calc_at++;
    if (*calc_at == '-') { minus = true; calc_at++; }     // -2^2 is -4
    double v = calc_value();
    if (*calc_at == '^' && !calc_error) {
        calc_at++;
        if (++calc_depth > 20) { calc_error = "too many ^"; return 0; }
        v = pow(v, calc_power());
        calc_depth--;
    }
    return minus ? -v : v;
}

static double calc_product(void) {
    double v = calc_power();
    while (!calc_error && *calc_at && strchr("*/%", *calc_at)) {
        char op = *calc_at++;
        double b = calc_power();
        if (op == '*') v *= b;
        else if (b == 0) { if (!calc_error) calc_error = "can't divide by zero"; }
        else v = op == '/' ? v / b : fmod(v, b);
    }
    return v;
}

static double calc_sum(void) {
    double v = calc_product();
    while (!calc_error && (*calc_at == '+' || *calc_at == '-')) {
        char op = *calc_at++;
        double b = calc_product();
        v = op == '+' ? v + b : v - b;
    }
    return v;
}

static void cmd_calc(int argc, char **argv) {
    char text[LINE_LEN] = "";
    for (int i = 1; i < argc; i++) {
        strncat(text, argv[i], sizeof text - strlen(text) - 1);
        strncat(text, " ", sizeof text - strlen(text) - 1);
    }
    calc_at = text;
    calc_error = NULL;
    calc_depth = 0;
    double v = calc_sum();
    if (!calc_error && *calc_at) calc_error = "I don't understand that";
    if (!calc_error && !isfinite(v)) calc_error = "the result is too big or not a number";
    if (calc_error) err("calc: %s\n", calc_error);
    else if (v == floor(v) && fabs(v) < 1e15) out("%.0f\n", v == 0 ? 0.0 : v);
    else {
        // The Pico's printf leaves zeros at the end: 2.5000000
        snprintf(text, sizeof text, "%.8g", v);
        char *e = strchr(text, 'e'), *end = e ? e : text + strlen(text), *p = end;
        if (memchr(text, '.', (size_t)(end - text))) {
            while (p[-1] == '0') p--;
            if (p[-1] == '.') p--;
            memmove(p, end, strlen(end) + 1);
        }
        out("%s\n", text);
    }
}

static void cmd_uptime(int argc, char **argv) {
    (void)argc; (void)argv;
    unsigned long s = (unsigned long)(hal_now_us() / 1000000);
    out("up %luh %lum %lus\n", s / 3600, s / 60 % 60, s % 60);
}

static void cmd_status(int argc, char **argv) {
    (void)argc; (void)argv;
    unsigned long s = (unsigned long)(hal_now_us() / 1000000);
    int used, total, blink, running = 0;
    bool led;
    for (int i = 0; i < MAX_JOBS; i++) running += jobs[i].used;
    led_get(&led, &blink);
    out("picoos     %s, up %luh %lum %lus\n", VERSION, s / 3600, s / 60 % 60, s % 60);
    char text[120];
    clock_text(text, sizeof text);
    out("clock      %s\n", text);
    out("chip       %.1f C\n", (double)chip_temp());
    out("LED        %s\n", blink ? "blinking" : led ? "on" : "off");
    pins_status();
    if (fs_usage(&used, &total)) out("disk       %d KB used, %d KB free\n", used, total - used);
    else out("disk       not working\n");
    if (running) out("jobs       %d running, 'jobs' lists them\n", running);
    else out("jobs       none\n");
#if WIRELESS
    wifi_status(text, sizeof text);
    out("Wi-Fi      %s\n", text);
    out("web page   %s%s\n", web_is_on() ? "on" : "off", web_is_on() && !wifi_address() ? ", but Wi-Fi is not connected" : "");
    out("Bluetooth  %s\n", bt_status());
#endif
}

static void cmd_clear(int argc, char **argv) {
    (void)argc; (void)argv;
    out("\033[2J\033[H");
}

static const command_t SHELL_CMDS[] = {
    {"help",   0, 0, 0,      cmd_help,   "help [COMMAND]",   "show this list"},
    {"echo",   0, 0, 0,      cmd_echo,   "echo TEXT",        "print text"},
    {"calc",   1, 0, 0,      cmd_calc,   "calc 2*(3+4)",     "calculator: + - * / % ^ ( )"},
    {"sh",     1, 0, 0,      cmd_sh,     "sh FILE",          "run the commands in a file"},
    {"repeat", 2, 1, 0,      cmd_repeat, "repeat N COMMAND", "run it N times, 0 = until Ctrl+C"},
    {"sleep",  1, 0, 0,      cmd_sleep,  "sleep MS",         "wait, 1000 is one second"},
    {"every",  2, 1, NO_JOB, cmd_every,  "every MS COMMAND", "keep running it in the background"},
    {"at",     2, 1, NO_JOB, cmd_at,     "at HH:MM COMMAND", "run it once at that time"},
    {"daily",  2, 1, NO_JOB, cmd_at,     "daily HH:MM COMMAND", "run it every day at that time"},
    {"jobs",   0, 0, 0,      cmd_jobs,   "jobs",             "list background jobs"},
    {"kill",   1, 0, 0,      cmd_kill,   "kill N|all",       "stop a background job"},
    {"status", 0, 0, 0,      cmd_status, "status",           "everything at a glance"},
    {"uptime", 0, 0, 0,      cmd_uptime, "uptime",           "time since power-on"},
    {"clear",  0, 0, 0,      cmd_clear,  "clear",            "clear the screen"},
};
const group_t SHELL_GROUP = GROUP("SHELL", SHELL_CMDS);

// ---------------------------------------------------------------- line editor

static char line[LINE_LEN];
static int len, cur;            // length and cursor, in bytes
static char history[HISTORY][LINE_LEN];
static int history_count;

// Draws the prompt and the line. A line that is too wide scrolls sideways.
static void refresh(void) {
    char buf[PATH_LEN + LINE_LEN + 64];
    const char *dir = cwd;
    if (columns(cwd, (int)strlen(cwd)) > 30) {
        dir = cwd + strlen(cwd) - 27;
        while (is_cont(*dir)) dir++;
    }
    int n = snprintf(buf, sizeof buf, "\r\033[32mpico\033[0m:\033[34m%s%s\033[0m$ ", dir == cwd ? "" : "...", dir);
    int room = 79 - 7 - columns(dir, (int)strlen(dir)) - (dir == cwd ? 0 : 3);
    int start = 0;
    while (columns(line + start, cur - start) > room)
        do start++; while (is_cont(line[start]));
    int end = start;
    while (end < len && columns(line + start, end - start) < room)
        do end++; while (end < len && is_cont(line[end]));
    n += snprintf(buf + n, sizeof buf - (size_t)n, "%.*s\033[K", end - start, line + start);
    int back = columns(line + cur, end - cur);
    if (back) n += snprintf(buf + n, sizeof buf - (size_t)n, "\033[%dD", back);
    hal_write(buf, n);
}

static void set_line(const char *text) {
    snprintf(line, sizeof line, "%s", text);
    len = cur = (int)strlen(line);
}

static bool insert(const char *s, int n) {
    if (len + n >= LINE_LEN) return false;
    memmove(line + cur + n, line + cur, (size_t)(len - cur + 1));
    memcpy(line + cur, s, (size_t)n);
    len += n;
    cur += n;
    return true;
}

static void delete_at(int pos) {
    if (pos < 0 || pos >= len) return;
    int n = 1;
    while (is_cont(line[pos + n])) n++;
    memmove(line + pos, line + pos + n, (size_t)(len - pos - n + 1));
    len -= n;
    cur = pos;
}

// Tab: looks at every possible ending of the word and keeps what they share.
static char tab_common[LFS_NAME_MAX + 2];
static int tab_hits;
static bool tab_print;

static void tab_offer(const char *name, const char *suffix, const char *prefix) {
    size_t n = strlen(prefix);
    if (strncmp(name, prefix, n) || (!n && name[0] == '.')) return;
    if (tab_print) out("%s%s  ", name, suffix);
    if (!tab_hits++) {
        snprintf(tab_common, sizeof tab_common, "%s%s", name, suffix);
    } else {
        size_t i = 0;
        while (tab_common[i] && tab_common[i] == name[i]) i++;
        while (i && is_cont(tab_common[i])) i--;
        tab_common[i] = 0;
    }
}

static void tab_scan(const char *word, bool command) {
    tab_hits = 0;
    if (command) {
        for (int g = 0; g < NGROUPS; g++)
            for (int i = 0; i < GROUPS[g]->count; i++) tab_offer(GROUPS[g]->cmds[i].name, " ", word);
        return;
    }
    char dir[LINE_LEN], path[PATH_LEN];
    const char *slash = strrchr(word, '/');
    snprintf(dir, sizeof dir, "%.*s", slash ? (int)(slash - word + 1) : 0, word);
    lfs_dir_t d;
    struct lfs_info info;
    if (!fs_ready || strlen(dir) + strlen(cwd) + 2 > PATH_LEN || !fs_path(*dir ? dir : ".", path)) return;
    if (lfs_dir_open(&lfs, &d, path)) return;
    while (lfs_dir_read(&lfs, &d, &info) > 0) {
        if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
        tab_offer(info.name, info.type == LFS_TYPE_DIR ? "/" : " ", slash ? slash + 1 : word);
    }
    lfs_dir_close(&lfs, &d);
}

static void complete(void) {
    char word[LINE_LEN];
    int start = cur;
    while (start && !strchr(" >;\"'", line[start - 1])) start--;
    int before = start;
    while (before && line[before - 1] == ' ') before--;
    bool command = !before || line[before - 1] == ';';
    snprintf(word, sizeof word, "%.*s", cur - start, line + start);
    if (command && !*word) return;
    tab_print = false;
    tab_scan(word, command);
    if (!tab_hits) return;
    const char *slash = command ? NULL : strrchr(word, '/');
    size_t have = strlen(slash ? slash + 1 : word), full = strlen(tab_common);
    if (full > have) {
        insert(tab_common + have, (int)(full - have));
    } else if (tab_hits > 1) {
        hal_write("\n", 1);
        tab_print = true;
        tab_scan(word, command);
        hal_write("\n", 1);
    }
}

bool read_secret(const char *question, char *text, int size) {
    int n = 0;
    err("%s", question);
    while (true) {
        int c = key_read(10000);
        if (c < 0 && hal_connected()) continue;
        if (c < 0 || c == CTRL('C')) { interrupted = true; err("\n"); return false; }
        if (c == '\r' || c == '\n') { text[n] = 0; err("\n"); return true; }
        if (c == 8 || c == 127) {
            if (n) { n--; if (!is_cont(text[n])) err("\b \b"); }
        } else if (c >= 32 && c < 256 && n < size - 1) {
            text[n++] = (char)c;
            if (!is_cont((char)c)) err("*");
        }
    }
}

// Returns false if the terminal was closed.
static bool read_line(void) {
    int at = history_count;
    set_line("");
    interrupted = false;
    refresh();
    at_prompt = true;
    while (true) {
        int c = key_read(10000);
        int oldest = history_count > HISTORY ? history_count - HISTORY : 0;
        if (c < 0) {
            if (hal_connected()) continue;
            at_prompt = false;
            return false;
        }
        if (c == '\r' || c == '\n' || c == CTRL('C')) {
            cur = len;
            refresh();
            hal_write(c == CTRL('C') ? "^C\n" : "\n", c == CTRL('C') ? 3 : 1);
            if (c == CTRL('C')) set_line("");
            at_prompt = false;
            if (len && (!history_count || strcmp(history[(history_count - 1) % HISTORY], line)))
                strcpy(history[history_count++ % HISTORY], line);
            return true;
        }
        if (c == KEY_UP && at > oldest) set_line(history[--at % HISTORY]);
        else if (c == KEY_DOWN && at < history_count) {
            at++;
            set_line(at == history_count ? "" : history[at % HISTORY]);
        }
        else if (c == KEY_LEFT && cur) do cur--; while (cur && is_cont(line[cur]));
        else if (c == KEY_RIGHT && cur < len) do cur++; while (is_cont(line[cur]));
        else if (c == KEY_HOME) cur = 0;
        else if (c == KEY_END || c == CTRL('E')) cur = len;
        else if (c == KEY_DEL) delete_at(cur);
        else if (c == CTRL('U')) set_line("");
        else if (c == CTRL('L')) hal_write("\033[2J\033[H", 7);
        else if (c == '\t') complete();
        else if ((c == 8 || c == 127) && cur) {
            int pos = cur - 1;
            while (pos && is_cont(line[pos])) pos--;
            delete_at(pos);
        }
        else if (c >= 32 && c < 256 && c != 127) {
            char ch = (char)c;
            insert(&ch, 1);
        }
        else continue;
        refresh();
    }
}

void os_run(void) {
    char boot[] = "sh /boot.sh";
    struct lfs_info info;
    clock_start();
    if (fs_ready && lfs_stat(&lfs, "/boot.sh", &info) == 0) {
        in_boot = true;
        run_line(boot);
        in_boot = false;
    }
    while (true) {
        while (!hal_connected()) { background(); hal_getchar(1000); }
        ahead_len = 0;
        uint64_t settle = hal_now_us() + 200000;
        while (hal_now_us() < settle) background();
        err("\npicoos on Raspberry Pi Pico. Type 'help' for commands.\n");
        if (!fs_ready) err("The disk can't be read, so files don't work. 'format yes' erases it and starts fresh.\n");
        while (read_line()) run_line(line);
    }
}
