// Pins, the LED and the board itself. Based on picoshell.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "pico/unique_id.h"
#ifdef CYW43_WL_GPIO_LED_PIN
#include "pico/cyw43_arch.h"
#endif
#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/pwm.h"
#include "hardware/watchdog.h"
#include "os.h"

#if PICO_RP2350
#define CHIP "RP2350"
#define RAM_KB 520
#else
#define CHIP "RP2040"
#define RAM_KB 264
#endif

// ---------------------------------------------------------------- pins

// GP23, 24, 25 and 29 are missing: the board uses them for the Wi-Fi chip.
static const struct { uint8_t gp, phys; } PINS[] = {
    {0, 1},   {1, 2},   {2, 4},   {3, 5},   {4, 6},   {5, 7},   {6, 9},
    {7, 10},  {8, 11},  {9, 12},  {10, 14}, {11, 15}, {12, 16}, {13, 17},
    {14, 19}, {15, 20}, {16, 21}, {17, 22}, {18, 24}, {19, 25}, {20, 26},
    {21, 27}, {22, 29}, {26, 31}, {27, 32}, {28, 34},
};
#define NPINS ((int)(sizeof PINS / sizeof PINS[0]))

typedef enum { MODE_IN, MODE_OUT, MODE_PWM } pin_mode_t;
static struct { pin_mode_t mode; int duty; int hz; } state[30];

typedef enum { P_NONE, P_SLOW, P_LOW, P_HIGH, P_CHANGING } probe_t;

static int phys_of(int gp) {
    for (int i = 0; i < NPINS; i++)
        if (PINS[i].gp == gp) return PINS[i].phys;
    return -1;
}

// Is something wired to the pin? Only the chip's weak internal resistors
// (~50k) are used, so this cannot harm whatever is connected.
// A free pin follows the resistor both ways; a wired one is held in place.
static probe_t probe(int gp) {
    bool up = gpio_is_pulled_up(gp), down = gpio_is_pulled_down(gp);

    // The input stays off while the pin settles: early RP2350 chips have a
    // bug (E9) where an enabled input can hold a pulled-down pin high.
    gpio_set_input_enabled(gp, false);
    gpio_pull_down(gp);
    busy_wait_us(300);
    gpio_set_input_enabled(gp, true);
    busy_wait_us(1);
    bool low_test = gpio_get(gp);

    gpio_pull_up(gp);
    uint64_t start = time_us_64();
    uint64_t took = 0;
    while (!gpio_get(gp) && took < 2000) took = time_us_64() - start;
    busy_wait_us(5);
    bool high_test = gpio_get(gp);

    gpio_set_pulls(gp, up, down);

    if (low_test && high_test) return P_HIGH;
    if (!low_test && !high_test) return P_LOW;
    if (low_test) return P_CHANGING;
    return took > 5 ? P_SLOW : P_NONE;
}

static const char *probe_text(probe_t p) {
    switch (p) {
        case P_NONE: return "nothing detected";
        case P_SLOW: return "SOMETHING: capacitor or long wire";
        case P_LOW:  return "CONNECTED, held LOW  (GND, LED, resistor, button...)";
        case P_HIGH: return "CONNECTED, held HIGH (3V3, pull-up, sensor output...)";
        default:     return "CONNECTED, signal is changing";
    }
}

static void to_input(int gp) {
    gpio_init(gp);
    gpio_disable_pulls(gp);
    state[gp].mode = MODE_IN;
}

// Drive a pin, then read it back. If it did not reach the level we asked for,
// it is fighting something (such as a short), so let go straight away.
static bool drive(int gp, bool level) {
    gpio_init(gp);
    gpio_put(gp, level);
    gpio_set_dir(gp, GPIO_OUT);
    busy_wait_us(20);
    if (gpio_get(gp) != level) {
        to_input(gp);
        err("GP%d: stopped. It is wired to %s, so driving it %s would be a short.\n",
               gp, level ? "GND" : "3V3", level ? "HIGH" : "LOW");
        return false;
    }
    state[gp].mode = MODE_OUT;
    return true;
}

static float read_volts(int gp) {
    bool up = gpio_is_pulled_up(gp), down = gpio_is_pulled_down(gp);
    adc_gpio_init(gp);
    adc_select_input(gp - 26);
    busy_wait_us(50);
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) sum += adc_read();
    gpio_init(gp);
    gpio_set_pulls(gp, up, down);
    return (float)sum / 16.0f * 3.3f / 4096.0f;
}

static void mode_text(int gp, char *buf, size_t size) {
    if (state[gp].mode == MODE_OUT)
        snprintf(buf, size, "output %s", gpio_get_out_level(gp) ? "HIGH" : "LOW");
    else if (state[gp].mode == MODE_PWM)
        snprintf(buf, size, "pwm %d%%", state[gp].duty);
    else
        snprintf(buf, size, "input%s", gpio_is_pulled_up(gp) ? " (up)"
                                       : gpio_is_pulled_down(gp) ? " (down)" : "");
}

// Accepts "15" or "gp15".
static bool parse_pin(const char *s, int *gp) {
    const char *digits = s;
    if (tolower((unsigned char)s[0]) == 'g' && tolower((unsigned char)s[1]) == 'p') digits += 2;
    if (!parse_int(digits, gp) || phys_of(*gp) < 0) {
        err("%s: no such pin. Use GP0-GP22 or GP26-GP28.\n", s);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- LED

static int led_blink_ms;
static bool led_works, led_on, led_want;
static uint64_t led_next;

static void led_write(bool on) {
    led_on = led_want = on;
#ifdef CYW43_WL_GPIO_LED_PIN
    if (led_works) cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on);
#else
    gpio_put(PICO_DEFAULT_LED_PIN, on);
#endif
}

static void led_start(void) {
#ifdef CYW43_WL_GPIO_LED_PIN
    led_works = cyw43_arch_init() == 0;     // the LED is wired to the Wi-Fi chip
#else
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    led_works = true;
#endif
}

// The web page calls these while the Wi-Fi chip is busy, so they only note what
// is wanted. pins_background() does it.
void led_set(bool on) { led_blink_ms = 0; led_want = on; }
void led_blink(int ms) { led_blink_ms = ms; led_next = 0; }
void led_get(bool *on, int *blink_ms) { *on = led_want; *blink_ms = led_blink_ms; }

// Runs whenever the OS is waiting for something.
void pins_background(void) {
    if (led_blink_ms && time_us_64() >= led_next) {
        led_want = !led_on;
        led_next = time_us_64() + (uint64_t)led_blink_ms * 1000;
    }
    if (led_want != led_on) led_write(led_want);
}

// ---------------------------------------------------------------- commands

static void cmd_pins(int argc, char **argv) {
    (void)argc; (void)argv;
    int found = 0;
    out("PIN   BOARD  MODE          WHAT I SEE\n");
    for (int i = 0; i < NPINS; i++) {
        int gp = PINS[i].gp;
        char mode[24];
        mode_text(gp, mode, sizeof mode);
        out("GP%-3d #%-5d %-13s ", gp, PINS[i].phys, mode);
        if (state[gp].mode != MODE_IN) {
            out("driven by you, not tested\n");
            continue;
        }
        probe_t p = probe(gp);
        if (p != P_NONE) found++;
        out("%s\n", probe_text(p));
    }
    out("\n%d pin(s) with something on them. 'pin N' for details, 'links' for pins joined together.\n", found);
}

static void cmd_pin(int argc, char **argv) {
    int gp;
    if (!parse_pin(argv[1], &gp)) return;
    (void)argc;
    char mode[24];
    mode_text(gp, mode, sizeof mode);
    out("GP%d, board pin #%d\n", gp, phys_of(gp));
    out("  mode      %s\n", mode);
    out("  level     %s\n", gpio_get(gp) ? "HIGH" : "LOW");
    if (state[gp].mode == MODE_IN) {
        out("  wiring    %s\n", probe_text(probe(gp)));
        if (gp >= 26) out("  voltage   %.2f V\n", read_volts(gp));
    } else {
        out("  wiring    not tested while you drive it ('release %d' first)\n", gp);
    }
    static const char *uart[] = {"TX", "RX", "CTS", "RTS"};
    static const char *spi[] = {"RX", "CSn", "SCK", "TX"};
    out("  can be    GPIO, PWM%d%c, I2C%d %s, SPI%d %s, UART%d %s%s\n",
           (gp / 2) % 8, gp % 2 ? 'B' : 'A',
           (gp / 2) % 2, gp % 2 ? "SCL" : "SDA",
           (gp / 8) % 2, spi[gp % 4],
           ((gp + 4) / 8) % 2, uart[gp % 4],
           gp >= 26 ? ", analog input" : "");
}

// With b left loose, does it follow a's weak resistor both ways?
static bool linked(int a, int b) {
    bool follows = true;
    for (int level = 1; level >= 0 && follows; level--) {
        gpio_set_input_enabled(b, false);
        gpio_set_pulls(a, !level, level);   // start both at the opposite level
        gpio_set_pulls(b, !level, level);
        busy_wait_us(100);
        gpio_disable_pulls(b);
        gpio_set_pulls(a, level, !level);
        busy_wait_us(100);
        gpio_set_input_enabled(b, true);
        busy_wait_us(1);
        follows = gpio_get(b) == (bool)level;
    }
    return follows;
}

static void cmd_links(int argc, char **argv) {
    (void)argc; (void)argv;
    bool ok[30] = {false};
    int found = 0;
    for (int i = 0; i < NPINS; i++) {
        int gp = PINS[i].gp;
        if (state[gp].mode != MODE_IN) continue;
        probe_t p = probe(gp);
        ok[gp] = p == P_NONE || p == P_SLOW;
    }
    for (int i = 0; i < NPINS; i++)
        for (int j = i + 1; j < NPINS; j++) {
            int a = PINS[i].gp, b = PINS[j].gp;
            if (!ok[a] || !ok[b]) continue;
            bool au = gpio_is_pulled_up(a), ad = gpio_is_pulled_down(a);
            bool bu = gpio_is_pulled_up(b), bd = gpio_is_pulled_down(b);
            bool yes = linked(a, b);
            gpio_set_pulls(a, au, ad);
            gpio_set_pulls(b, bu, bd);
            if (yes) {
                out("GP%d <--> GP%d\n", a, b);
                found++;
            }
        }
    if (!found) out("No pins are joined to each other.\n");
}

static void cmd_set(int argc, char **argv) {
    int gp;
    (void)argc;
    if (!parse_pin(argv[1], &gp)) return;
    bool high = !strcmp(argv[2], "1") || !strcmp(argv[2], "on") || !strcmp(argv[2], "high");
    bool low = !strcmp(argv[2], "0") || !strcmp(argv[2], "off") || !strcmp(argv[2], "low");
    if (!high && !low) {
        err("usage: set PIN 0|1\n");
        return;
    }
    if (drive(gp, high)) say("GP%d is now %s\n", gp, high ? "HIGH (3.3 V)" : "LOW (0 V)");
}

static void cmd_toggle(int argc, char **argv) {
    int gp;
    (void)argc;
    if (!parse_pin(argv[1], &gp)) return;
    bool high = state[gp].mode != MODE_OUT || !gpio_get_out_level(gp);
    if (drive(gp, high)) say("GP%d is now %s\n", gp, high ? "HIGH (3.3 V)" : "LOW (0 V)");
}

// if 15 0 led on
static void cmd_if(int argc, char **argv) {
    int gp, level;
    if (argc < 4 || !parse_int(argv[2], &level) || (level != 0 && level != 1)) {
        err("usage: if PIN 0|1 COMMAND\n");
        return;
    }
    if (parse_pin(argv[1], &gp) && gpio_get(gp) == (bool)level) run_line(argv[3]);
}

static void cmd_get(int argc, char **argv) {
    int gp;
    (void)argc;
    if (parse_pin(argv[1], &gp)) out("%d\n", gpio_get(gp));
}

static void cmd_pull(int argc, char **argv) {
    int gp;
    (void)argc;
    if (!parse_pin(argv[1], &gp)) return;
    bool up = !strcmp(argv[2], "up"), down = !strcmp(argv[2], "down");
    if (!up && !down && strcmp(argv[2], "off")) {
        err("usage: pull PIN up|down|off\n");
        return;
    }
    if (state[gp].mode != MODE_IN) to_input(gp);
    gpio_set_pulls(gp, up, down);
    say("GP%d is an input, pull %s\n", gp, argv[2]);
}

static void cmd_pwm(int argc, char **argv) {
    int gp, duty, hz = 1000;
    if (!parse_pin(argv[1], &gp)) return;
    if (!parse_int(argv[2], &duty) || duty < 0 || duty > 100 ||
        (argc > 3 && (!parse_int(argv[3], &hz) || hz < 10 || hz > 100000))) {
        err("usage: pwm PIN PERCENT [HZ]   percent 0-100, hz 10-100000\n");
        return;
    }
    uint slice = pwm_gpio_to_slice_num(gp);
    for (int i = 0; i < NPINS; i++) {
        int other = PINS[i].gp;
        if (other == gp || state[other].mode != MODE_PWM || pwm_gpio_to_slice_num(other) != slice) continue;
        if (pwm_gpio_to_channel(other) == pwm_gpio_to_channel(gp) || state[other].hz != hz) {
            err("GP%d shares its PWM hardware with GP%d (%d Hz). 'release %d' first or pick another pin.\n",
                   gp, other, state[other].hz, other);
            return;
        }
    }
    if (state[gp].mode != MODE_PWM && (!drive(gp, true) || !drive(gp, false))) return;

    float clk = (float)clock_get_hz(clk_sys);
    float div = clk / ((float)hz * 65536.0f);
    if (div < 1.0f) div = 1.0f;
    uint32_t top = (uint32_t)(clk / (div * (float)hz)) - 1;
    if (top > 65534) top = 65534;
    pwm_set_clkdiv(slice, div);
    pwm_set_wrap(slice, (uint16_t)top);
    pwm_set_gpio_level(gp, (uint16_t)((top + 1) * (uint32_t)duty / 100));
    gpio_set_function(gp, GPIO_FUNC_PWM);
    pwm_set_enabled(slice, true);
    state[gp].mode = MODE_PWM;
    state[gp].duty = duty;
    state[gp].hz = hz;
    say("GP%d: PWM %d%% at %d Hz\n", gp, duty, hz);
}

static void cmd_release(int argc, char **argv) {
    int gp;
    (void)argc;
    if (!strcmp(argv[1], "all")) {
        for (int i = 0; i < NPINS; i++) to_input(PINS[i].gp);
        say("All pins released\n");
    } else if (parse_pin(argv[1], &gp)) {
        to_input(gp);
        say("GP%d released\n", gp);
    }
}

static void cmd_adc(int argc, char **argv) {
    int only = -1;
    if (argc > 1) {
        if (!parse_pin(argv[1], &only)) return;
        if (only < 26) {
            err("Only GP26, GP27 and GP28 can measure voltage.\n");
            return;
        }
    }
    for (int gp = 26; gp <= 28; gp++) {
        if (only >= 0 && gp != only) continue;
        if (state[gp].mode != MODE_IN) {
            out("GP%d  in use as an output\n", gp);
            continue;
        }
        bool loose = probe(gp) == P_NONE;
        out("GP%d  %.2f V%s\n", gp, read_volts(gp), loose ? "  (nothing detected, so this is noise)" : "");
    }
}

static const char *i2c_guess(int addr) {
    switch (addr) {
        case 0x1e: return "compass (HMC5883L)?";
        case 0x20: case 0x21: case 0x22: case 0x23: return "I/O expander or light sensor?";
        case 0x27: case 0x3f: return "LCD text display?";
        case 0x29: return "distance sensor (VL53L0X)?";
        case 0x38: return "temperature/humidity (AHT20)?";
        case 0x3c: case 0x3d: return "OLED display?";
        case 0x40: return "current or humidity sensor?";
        case 0x48: return "ADC or temperature sensor?";
        case 0x50: return "EEPROM memory?";
        case 0x68: return "clock (DS3231) or motion sensor (MPU6050)?";
        case 0x76: case 0x77: return "pressure/temperature (BMP280/BME280)?";
        default: return "unknown device";
    }
}

static void cmd_i2c(int argc, char **argv) {
    int sda = 4, scl = 5;
    if (argc == 2) {
        err("usage: i2c [SDA SCL]\n");
        return;
    }
    if (argc > 2 && (!parse_pin(argv[1], &sda) || !parse_pin(argv[2], &scl))) return;
    if (sda % 2 != 0 || scl % 2 != 1 || (sda / 2) % 2 != (scl / 2) % 2) {
        err("Those two can't be an I2C pair. Try 'i2c 4 5' or 'i2c 0 1'.\n");
        return;
    }
    if (state[sda].mode != MODE_IN || state[scl].mode != MODE_IN) {
        err("GP%d or GP%d is being driven. Release them first.\n", sda, scl);
        return;
    }
    if (probe(sda) == P_LOW || probe(scl) == P_LOW) {
        err("A line is stuck LOW, so I2C can't work. Check the wiring and power.\n");
        return;
    }
    i2c_inst_t *bus = (sda / 2) % 2 ? i2c1 : i2c0;
    i2c_init(bus, 100000);
    gpio_set_function(sda, GPIO_FUNC_I2C);
    gpio_set_function(scl, GPIO_FUNC_I2C);
    gpio_pull_up(sda);
    gpio_pull_up(scl);
    busy_wait_us(100);
    out("Scanning I2C on SDA=GP%d SCL=GP%d...\n", sda, scl);
    int found = 0;
    for (int addr = 0x08; addr < 0x78; addr++) {
        uint8_t byte;
        if (i2c_read_timeout_us(bus, addr, &byte, 1, false, 2000) == 1) {
            out("  0x%02x  %s\n", addr, i2c_guess(addr));
            found++;
        }
    }
    out("%d device(s) found\n", found);
    i2c_deinit(bus);
    to_input(sda);
    to_input(scl);
}

static void cmd_watch(int argc, char **argv) {
    int pins[MAX_ARGS], last[MAX_ARGS], n = argc - 1;
    for (int i = 0; i < n; i++) {
        if (!parse_pin(argv[i + 1], &pins[i])) return;
        last[i] = -1;
    }
    say("Watching, press any key to stop\n");
    uint64_t start = time_us_64();
    do {
        for (int i = 0; i < n; i++) {
            int now = gpio_get(pins[i]);
            if (now == last[i]) continue;
            last[i] = now;
            out("[%8.3f s] GP%d %s\n", (double)(time_us_64() - start) / 1e6, pins[i], now ? "HIGH" : "LOW");
        }
    } while (key_wait(1000) < 0 && hal_connected());
}

static void cmd_led(int argc, char **argv) {
    int ms = 250;
    if (!led_works) { err("The Wi-Fi chip did not start, so the LED can't be used.\n"); return; }
    if (!strcmp(argv[1], "on") || !strcmp(argv[1], "off")) {
        led_blink_ms = 0;
        led_write(!strcmp(argv[1], "on"));
    } else if (!strcmp(argv[1], "toggle")) {
        led_blink_ms = 0;
        led_write(!led_on);
    } else if (!strcmp(argv[1], "blink") && (argc < 3 || (parse_int(argv[2], &ms) && ms >= 20 && ms <= 10000))) {
        led_blink(ms);
    } else {
        err("usage: led on|off|toggle|blink [MS]   ms 20-10000\n");
    }
}

void pins_status(void) {
    int n = 0;
    for (int i = 0; i < NPINS; i++) {
        int gp = PINS[i].gp;
        char mode[24];
        if (state[gp].mode == MODE_IN) continue;
        mode_text(gp, mode, sizeof mode);
        out("%s GP%d %s", n++ ? "," : "pins      ", gp, mode);
    }
    out("%s\n", n ? "" : "pins       none in use as output");
}

float chip_temp(void) {
    adc_select_input(ADC_TEMPERATURE_CHANNEL_NUM);
    busy_wait_us(50);
    float v = (float)adc_read() * 3.3f / 4096.0f;
    return 27.0f - (v - 0.706f) / 0.001721f;
}

static void cmd_temp(int argc, char **argv) {
    (void)argc; (void)argv;
    out("%.1f C%s\n", (double)chip_temp(),
        redirected() ? "" : " (chip temperature, only roughly accurate)");
}

static void cmd_info(int argc, char **argv) {
    (void)argc; (void)argv;
    char id[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    int used, total;
    pico_get_unique_board_id_string(id, sizeof id);
    out("system  picoos " VERSION "\n");
    out("board   %s\n", PICO_BOARD);
    out("chip    %s, %lu MHz\n", CHIP, (unsigned long)(clock_get_hz(clk_sys) / 1000000));
    out("memory  %d KB RAM, %d MB flash\n", RAM_KB, PICO_FLASH_SIZE_BYTES / (1024 * 1024));
    if (fs_usage(&used, &total)) out("disk    %d KB used of %d KB\n", used, total);
    out("serial  %s\n", id);
}

static void cmd_reboot(int argc, char **argv) {
    (void)argc; (void)argv;
    say("Rebooting, reconnect in a few seconds\n");
    sleep_ms(100);
    watchdog_reboot(0, 0, 10);
    while (true) tight_loop_contents();
}

static void cmd_bootsel(int argc, char **argv) {
    (void)argc; (void)argv;
    say("Switching to the RP2350 USB drive, copy a .uf2 onto it\n");
    sleep_ms(100);
    reset_usb_boot(0, 0);
}

static const command_t PIN_CMDS[] = {
    {"pins",    0, 0, 0, cmd_pins,    "pins",                "check every pin for something connected"},
    {"pin",     1, 0, 0, cmd_pin,     "pin N",               "details of one pin and what it can do"},
    {"links",   0, 0, 0, cmd_links,   "links",               "find pins wired to each other"},
    {"i2c",     0, 0, 0, cmd_i2c,     "i2c [SDA SCL]",       "find I2C sensors and displays (default 4 5)"},
    {"adc",     0, 0, 0, cmd_adc,     "adc [N]",             "measure voltage on GP26-GP28"},
    {"get",     1, 0, 0, cmd_get,     "get N",               "read a pin, prints 0 or 1"},
    {"watch",   1, 0, NO_JOB | NO_BOOT | NO_PHONE, cmd_watch, "watch N...", "show pins changing live"},
    {"set",     2, 0, 0, cmd_set,     "set N 0|1",           "drive a pin LOW or HIGH"},
    {"toggle",  1, 0, 0, cmd_toggle,  "toggle N",            "switch a pin to the other level"},
    {"pwm",     2, 0, 0, cmd_pwm,     "pwm N PERCENT [HZ]",  "dim an LED"},
    {"pull",    2, 0, 0, cmd_pull,    "pull N up|down|off",  "internal resistor, for buttons"},
    {"release", 1, 0, 0, cmd_release, "release N|all",       "stop driving a pin"},
    {"if",      3, 2, 0, cmd_if,      "if N 0|1 COMMAND",    "run it only if the pin is at that level"},
    {"led",     1, 0, 0, cmd_led,     "led on|off|toggle|blink [MS]", "the LED on the board"},
    {"temp",    0, 0, 0, cmd_temp,    "temp",                "chip temperature"},
    {"info",    0, 0, 0, cmd_info,    "info",                "about this board"},
    {"reboot",  0, 0, NO_JOB | NO_BOOT, cmd_reboot,  "reboot",  "restart the board"},
    {"bootsel", 0, 0, NO_JOB | NO_BOOT | NO_PHONE, cmd_bootsel, "bootsel", "load a new program without the button"},
};
const group_t PIN_GROUP = GROUP("PINS AND BOARD", PIN_CMDS);

// Returns false if the Wi-Fi chip does not work.
bool pins_start(void) {
    led_start();
    adc_init();
    adc_set_temp_sensor_enabled(true);
    for (int i = 0; i < NPINS; i++) to_input(PINS[i].gp);
    led_write(true);                    // lit = the OS is running
    return led_works;
}
