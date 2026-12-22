// Everything that touches the Pico itself, except the pin commands (pins.c).
#include <string.h>
#include "pico/stdlib.h"
#include "pico/stdio.h"
#include "pico/rand.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "os.h"

#if WIRELESS
#include "pico/cyw43_arch.h"
#endif

bool pins_start(void);
void pins_background(void);
static bool radio;

// The disk is 1 MB near the end of flash, far away from the program, so your
// files survive loading a new .uf2. The very last sector stays unused: loading
// a .uf2 can overwrite it on RP2350 (chip erratum E10). The two sectors before the
// disk hold the Bluetooth pairing keys, see PICO_FLASH_BANK_STORAGE_OFFSET.
#define DISK_SIZE (1024 * 1024)
#define DISK_START (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE - DISK_SIZE)

#if WIRELESS
#include "pico/btstack_flash_bank.h"
_Static_assert(PICO_FLASH_BANK_STORAGE_OFFSET + PICO_FLASH_BANK_TOTAL_SIZE <= DISK_START, "Bluetooth keys would damage the disk");
#endif

static uint32_t disk_address(lfs_block_t block, lfs_off_t off) {
    return DISK_START + block * FLASH_SECTOR_SIZE + off;
}

static int disk_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buf, lfs_size_t size) {
    (void)c;
    memcpy(buf, (const void *)(XIP_BASE + disk_address(block, off)), size);
    return 0;
}

// Programs run from flash, so nothing else may run while it is being written.
// littlefs always hands us a buffer in RAM, which flash_range_program needs.
static int disk_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buf, lfs_size_t size) {
    (void)c;
    uint32_t irq = save_and_disable_interrupts();
    flash_range_program(disk_address(block, off), buf, size);
    restore_interrupts(irq);
    return 0;
}

static int disk_erase(const struct lfs_config *c, lfs_block_t block) {
    (void)c;
    uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(disk_address(block, 0), FLASH_SECTOR_SIZE);
    restore_interrupts(irq);
    return 0;
}

static int disk_sync(const struct lfs_config *c) { (void)c; return 0; }

const struct lfs_config hal_disk = {
    .read = disk_read, .prog = disk_prog, .erase = disk_erase, .sync = disk_sync,
    .read_size = 1, .prog_size = FLASH_PAGE_SIZE,
    .block_size = FLASH_SECTOR_SIZE, .block_count = DISK_SIZE / FLASH_SECTOR_SIZE,
    .block_cycles = 500, .cache_size = FLASH_PAGE_SIZE, .lookahead_size = 32,
};

uint64_t hal_now_us(void) { return time_us_64(); }
uint32_t hal_random(void) { return get_rand_32(); }

// The radios need attention all the time, so look after them while waiting for a key.
int hal_getchar(uint32_t us) {
#if WIRELESS
    if (radio) {
        absolute_time_t end = make_timeout_time_us(us);
        while (true) {
            cyw43_arch_poll();
            int c = getchar_timeout_us(0);
            if (c >= 0 || time_reached(end)) return c >= 0 ? c : -1;
            absolute_time_t soon = make_timeout_time_us(1000);
            cyw43_arch_wait_for_work_until(absolute_time_diff_us(soon, end) < 0 ? end : soon);
        }
    }
#endif
    int c = getchar_timeout_us(us);
    return c >= 0 ? c : -1;
}

bool hal_radio(void) {
    if (!radio) err("The Wi-Fi chip did not start. Unplug the Pico and try again.\n");
    return radio;
}

void hal_background(void) {
#if WIRELESS
    if (radio) { cyw43_arch_poll(); wifi_background(); }
#endif
    pins_background();
}
bool hal_connected(void) { return stdio_usb_connected(); }
void hal_write(const char *s, int len) { stdio_put_string(s, len, false, true); }

static void start(void) {
    fs_start();             // before USB: erasing flash pauses everything else
    stdio_init_all();
    radio = pins_start();
#if WIRELESS
    if (radio) wifi_start();
#endif
    os_run();
}

// The normal 2-4 KB stack is too small for scripts inside scripts with the radios
// working in between, so use our own: 32 KB.
static uint32_t stack[8192] __attribute__((aligned(8)));

// The RP2350 stops the program if the stack goes below a limit, and the boot code
// may have set one. So move the limit first, then the stack.
static void __attribute__((naked, noinline)) run_on_stack(void (*fn)(void), uint32_t *top, uint32_t *bottom) {
    (void)fn; (void)top; (void)bottom;
    __asm volatile(
#if __ARM_ARCH >= 8
        "msr msplim, r2\n"
#endif
        "mov sp, r1\n"
        "bx r0\n");
}

int main(void) {
    run_on_stack(start, stack + sizeof stack / sizeof stack[0], stack);
}
