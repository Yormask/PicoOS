// Runs the shell, files and editor on a PC, with a fake disk in memory. For testing.
// With PICOOS_DISK=file set, the disk is loaded from and saved to that file.
// PICOOS_CUT=n pulls the plug: the program dies halfway through the n-th disk write.
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "os.h"

#define BLOCKS 256
static unsigned char disk[BLOCKS][4096];
static bool closed;
static int cut, writes;

static void store(void) {
    const char *name = getenv("PICOOS_DISK");
    FILE *f = name ? fopen(name, "wb") : NULL;
    if (f) { fwrite(disk, sizeof disk, 1, f); fclose(f); }
}

static int rd(const struct lfs_config *c, lfs_block_t b, lfs_off_t o, void *p, lfs_size_t n) {
    (void)c; memcpy(p, disk[b] + o, n); return 0;
}
static int wr(const struct lfs_config *c, lfs_block_t b, lfs_off_t o, const void *p, lfs_size_t n) {
    (void)c;
    if (o % 256 || n % 256) abort();
    bool die = cut && ++writes == cut;
    for (lfs_size_t i = 0; i < (die ? n / 2 : n); i++) disk[b][o + i] &= ((const unsigned char *)p)[i];
    if (die) { store(); _exit(9); }
    return 0;
}
static int er(const struct lfs_config *c, lfs_block_t b) {
    (void)c;
    bool die = cut && ++writes == cut;
    memset(disk[b], 0xff, die ? 2048 : 4096);
    if (die) { store(); _exit(9); }
    return 0;
}
static int sy(const struct lfs_config *c) { (void)c; return 0; }
const struct lfs_config hal_disk = {
    .read = rd, .prog = wr, .erase = er, .sync = sy, .read_size = 1, .prog_size = 256,
    .block_size = 4096, .block_count = BLOCKS, .block_cycles = 500, .cache_size = 256, .lookahead_size = 32,
};

uint64_t hal_now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
int hal_getchar(uint32_t us) {
    struct pollfd p = {0, POLLIN, 0};
    unsigned char c;
    if (closed) return -1;
    if (poll(&p, 1, (int)((us + 999) / 1000)) <= 0) return -1;
    if (read(0, &c, 1) == 1 && c != CTRL('D')) return c;
    closed = true;
    return -1;
}
void hal_write(const char *s, int len) {
    for (int i = 0; i < len; i++) {
        if (s[i] == '\n' && !(i && s[i - 1] == '\r')) putchar('\r');
        putchar(s[i]);
    }
    fflush(stdout);
}
bool hal_connected(void) {
    static int asked;
    if (closed && ++asked > 20) exit(0);    // the OS noticed and is idle
    return !closed;
}
void hal_background(void) {}

static void cmd_led(int argc, char **argv) { (void)argc; out("[led %s]\n", argv[1]); }
static const command_t CMDS[] = {{"led", 1, 0, 0, cmd_led, "led on|off", "pretend LED"}};
const group_t PIN_GROUP = GROUP("PRETEND PINS", CMDS);

static struct termios before;
static void restore(void) { store(); tcsetattr(0, TCSANOW, &before); }
int main(void) {
    const char *name = getenv("PICOOS_DISK"), *n = getenv("PICOOS_CUT");
    memset(disk, 0xff, sizeof disk);
    FILE *f = name ? fopen(name, "rb") : NULL;
    if (f) { if (fread(disk, sizeof disk, 1, f) != 1) return 1; fclose(f); }
    if (n) cut = atoi(n);
    tcgetattr(0, &before);
    struct termios raw = before;
    cfmakeraw(&raw);
    tcsetattr(0, TCSANOW, &raw);
    atexit(restore);
    fs_start();
    os_run();
}
