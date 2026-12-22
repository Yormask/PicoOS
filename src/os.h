// picoos - a small command line OS for the Raspberry Pi Pico 2 W.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lfs.h"

#define LINE_LEN 160
#define PATH_LEN 128
#define MAX_ARGS 16
#undef CTRL
#define CTRL(c) ((c) & 0x1f)

// ---- commands. Each file has its own table, shell.c looks through all of them.
enum { NO_JOB = 1, NO_BOOT = 2 };   // not allowed in 'every' jobs / in boot.sh

typedef struct {
    const char *name;
    int min_args;
    int raw;        // if set: after this many arguments, the rest of the line is one argument
    int flags;
    void (*run)(int argc, char **argv);
    const char *usage, *help;
} command_t;

typedef struct { const char *title; const command_t *cmds; int count; } group_t;
extern const group_t SHELL_GROUP, FILE_GROUP, PIN_GROUP;
#define GROUP(title, table) { title, table, (int)(sizeof table / sizeof table[0]) }

// ---- shell.c
enum { KEY_UP = 1000, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN, KEY_DEL };

void os_run(void);                      // never returns
void run_line(const char *text);
void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // normal output, '>' redirects it
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // confirmations, silent in scripts and jobs
void err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // errors, never redirected
void out_write(const char *s, int len);
bool redirected(void);                  // is '>' active?
int key_wait(uint32_t us);              // one byte or -1. Background jobs run while waiting.
int key_read(uint32_t us);              // like key_wait, but understands arrow keys
bool pause_ms(uint32_t ms);             // false if Ctrl+C was pressed
bool stopped(void);                     // was Ctrl+C pressed?
bool parse_int(const char *s, int *out);
int columns(const char *s, int len);    // width on screen (UTF-8 aware)
static inline bool is_cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }
extern bool screen_busy;                // the editor owns the screen: jobs must not print

// ---- files.c
extern lfs_t lfs;
extern bool fs_ready;
extern char cwd[PATH_LEN];
void fs_start(void);
const char *fs_error(int code);
bool fs_path(const char *name, char *full);         // makes an absolute path, reports errors
char *fs_load(const char *path, int max, int *len); // malloc'd and 0-terminated, NULL on error
bool fs_save(const char *path, const char *data, int len);
bool fs_usage(int *used_kb, int *total_kb);

// ---- editor.c
void cmd_edit(int argc, char **argv);

// ---- the hardware: main_pico.c on the board, tests/host.c on a PC
extern const struct lfs_config hal_disk;
uint64_t hal_now_us(void);
int hal_getchar(uint32_t us);
void hal_write(const char *s, int len);
bool hal_connected(void);
void hal_background(void);
