// picoshell - a small Linux-style command line for the Raspberry Pi Pico 2 W.
// Talk to it over the USB cable:  picocom /dev/ttyACM0
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "pico/cyw43_arch.h"
#include "pico/unique_id.h"
#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/pwm.h"
#include "hardware/watchdog.h"

#define CTRL_C 3
#define LINE_MAX_LEN 80
#define HISTORY 8
#define MAX_ARGS 10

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
        printf("GP%d: stopped. It is wired to %s, so driving it %s would be a short.\n",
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

static void mode_text(int gp, char *out, size_t size) {
    if (state[gp].mode == MODE_OUT)
        snprintf(out, size, "output %s", gpio_get_out_level(gp) ? "HIGH" : "LOW");
    else if (state[gp].mode == MODE_PWM)
        snprintf(out, size, "pwm %d%%", state[gp].duty);
    else
        snprintf(out, size, "input%s", gpio_is_pulled_up(gp) ? " (up)"
                                       : gpio_is_pulled_down(gp) ? " (down)" : "");
}

// ---------------------------------------------------------------- arguments

static bool parse_int(const char *s, int *out) {
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end || v < -1000000 || v > 10000000) return false;
    *out = (int)v;
    return true;
}

// Accepts "15" or "gp15".
static bool parse_pin(const char *s, int *gp) {
    const char *digits = s;
    if (tolower((unsigned char)s[0]) == 'g' && tolower((unsigned char)s[1]) == 'p') digits += 2;
    if (!parse_int(digits, gp) || phys_of(*gp) < 0) {
        printf("%s: no such pin. Use GP0-GP22 or GP26-GP28.\n", s);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- LED

static int led_blink_ms;
static bool led_on;
static uint64_t led_next;

static void led_write(bool on) {
    led_on = on;
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on);
}

// Runs whenever the shell is waiting for a key.
static void background(void) {
    if (led_blink_ms && time_us_64() >= led_next) {
        led_write(!led_on);
        led_next = time_us_64() + (uint64_t)led_blink_ms * 1000;
    }
}

static int wait_key(uint32_t us) {
    background();
    return getchar_timeout_us(us);
}

// ---------------------------------------------------------------- commands

static void cmd_pins(int argc, char **argv) {
    (void)argc; (void)argv;
    int found = 0;
    printf("PIN   BOARD  MODE          WHAT I SEE\n");
    for (int i = 0; i < NPINS; i++) {
        int gp = PINS[i].gp;
        char mode[24];
        mode_text(gp, mode, sizeof mode);
        printf("GP%-3d #%-5d %-13s ", gp, PINS[i].phys, mode);
        if (state[gp].mode != MODE_IN) {
            printf("driven by you, not tested\n");
            continue;
        }
        probe_t p = probe(gp);
        if (p != P_NONE) found++;
        printf("%s\n", probe_text(p));
    }
    printf("\n%d pin(s) with something on them. 'pin N' for details, 'links' for pins joined together.\n", found);
}

static void cmd_pin(int argc, char **argv) {
    int gp;
    if (!parse_pin(argv[1], &gp)) return;
    (void)argc;
    char mode[24];
    mode_text(gp, mode, sizeof mode);
    printf("GP%d, board pin #%d\n", gp, phys_of(gp));
    printf("  mode      %s\n", mode);
    printf("  level     %s\n", gpio_get(gp) ? "HIGH" : "LOW");
    if (state[gp].mode == MODE_IN) {
        printf("  wiring    %s\n", probe_text(probe(gp)));
        if (gp >= 26) printf("  voltage   %.2f V\n", read_volts(gp));
    } else {
        printf("  wiring    not tested while you drive it ('release %d' first)\n", gp);
    }
    static const char *uart[] = {"TX", "RX", "CTS", "RTS"};
    static const char *spi[] = {"RX", "CSn", "SCK", "TX"};
    printf("  can be    GPIO, PWM%d%c, I2C%d %s, SPI%d %s, UART%d %s%s\n",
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
                printf("GP%d <--> GP%d\n", a, b);
                found++;
            }
        }
    if (!found) printf("No pins are joined to each other.\n");
}

static void cmd_set(int argc, char **argv) {
    int gp;
    (void)argc;
    if (!parse_pin(argv[1], &gp)) return;
    bool high = !strcmp(argv[2], "1") || !strcmp(argv[2], "on") || !strcmp(argv[2], "high");
    bool low = !strcmp(argv[2], "0") || !strcmp(argv[2], "off") || !strcmp(argv[2], "low");
    if (!high && !low) {
        printf("usage: set PIN 0|1\n");
        return;
    }
    if (drive(gp, high)) printf("GP%d is now %s\n", gp, high ? "HIGH (3.3 V)" : "LOW (0 V)");
}

static void cmd_get(int argc, char **argv) {
    int gp;
    (void)argc;
    if (parse_pin(argv[1], &gp)) printf("%d\n", gpio_get(gp));
}

static void cmd_pull(int argc, char **argv) {
    int gp;
    (void)argc;
    if (!parse_pin(argv[1], &gp)) return;
    bool up = !strcmp(argv[2], "up"), down = !strcmp(argv[2], "down");
    if (!up && !down && strcmp(argv[2], "off")) {
        printf("usage: pull PIN up|down|off\n");
        return;
    }
    if (state[gp].mode != MODE_IN) to_input(gp);
    gpio_set_pulls(gp, up, down);
    printf("GP%d is an input, pull %s\n", gp, argv[2]);
}

static void cmd_pwm(int argc, char **argv) {
    int gp, duty, hz = 1000;
    if (!parse_pin(argv[1], &gp)) return;
    if (!parse_int(argv[2], &duty) || duty < 0 || duty > 100 ||
        (argc > 3 && (!parse_int(argv[3], &hz) || hz < 10 || hz > 100000))) {
        printf("usage: pwm PIN PERCENT [HZ]   percent 0-100, hz 10-100000\n");
        return;
    }
    uint slice = pwm_gpio_to_slice_num(gp);
    for (int i = 0; i < NPINS; i++) {
        int other = PINS[i].gp;
        if (other == gp || state[other].mode != MODE_PWM || pwm_gpio_to_slice_num(other) != slice) continue;
        if (pwm_gpio_to_channel(other) == pwm_gpio_to_channel(gp) || state[other].hz != hz) {
            printf("GP%d shares its PWM hardware with GP%d (%d Hz). 'release %d' first or pick another pin.\n",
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
    printf("GP%d: PWM %d%% at %d Hz\n", gp, duty, hz);
}

static void cmd_release(int argc, char **argv) {
    int gp;
    (void)argc;
    if (!strcmp(argv[1], "all")) {
        for (int i = 0; i < NPINS; i++) to_input(PINS[i].gp);
        printf("All pins released\n");
    } else if (parse_pin(argv[1], &gp)) {
        to_input(gp);
        printf("GP%d released\n", gp);
    }
}

static void cmd_adc(int argc, char **argv) {
    int only = -1;
    if (argc > 1) {
        if (!parse_pin(argv[1], &only)) return;
        if (only < 26) {
            printf("Only GP26, GP27 and GP28 can measure voltage.\n");
            return;
        }
    }
    for (int gp = 26; gp <= 28; gp++) {
        if (only >= 0 && gp != only) continue;
        if (state[gp].mode != MODE_IN) {
            printf("GP%d  in use as an output\n", gp);
            continue;
        }
        bool loose = probe(gp) == P_NONE;
        printf("GP%d  %.2f V%s\n", gp, read_volts(gp), loose ? "  (nothing detected, so this is noise)" : "");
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
        printf("usage: i2c [SDA SCL]\n");
        return;
    }
    if (argc > 2 && (!parse_pin(argv[1], &sda) || !parse_pin(argv[2], &scl))) return;
    if (sda % 2 != 0 || scl % 2 != 1 || (sda / 2) % 2 != (scl / 2) % 2) {
        printf("Those two can't be an I2C pair. Try 'i2c 4 5' or 'i2c 0 1'.\n");
        return;
    }
    if (state[sda].mode != MODE_IN || state[scl].mode != MODE_IN) {
        printf("GP%d or GP%d is being driven. Release them first.\n", sda, scl);
        return;
    }
    if (probe(sda) == P_LOW || probe(scl) == P_LOW) {
        printf("A line is stuck LOW, so I2C can't work. Check the wiring and power.\n");
        return;
    }
    i2c_inst_t *bus = (sda / 2) % 2 ? i2c1 : i2c0;
    i2c_init(bus, 100000);
    gpio_set_function(sda, GPIO_FUNC_I2C);
    gpio_set_function(scl, GPIO_FUNC_I2C);
    gpio_pull_up(sda);
    gpio_pull_up(scl);
    busy_wait_us(100);
    printf("Scanning I2C on SDA=GP%d SCL=GP%d...\n", sda, scl);
    int found = 0;
    for (int addr = 0x08; addr < 0x78; addr++) {
        uint8_t byte;
        if (i2c_read_timeout_us(bus, addr, &byte, 1, false, 2000) == 1) {
            printf("  0x%02x  %s\n", addr, i2c_guess(addr));
            found++;
        }
    }
    printf("%d device(s) found\n", found);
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
    printf("Watching, press any key to stop\n");
    uint64_t start = time_us_64();
    do {
        for (int i = 0; i < n; i++) {
            int now = gpio_get(pins[i]);
            if (now == last[i]) continue;
            last[i] = now;
            printf("[%8.3f s] GP%d %s\n", (double)(time_us_64() - start) / 1e6, pins[i], now ? "HIGH" : "LOW");
        }
    } while (wait_key(1000) < 0);
}

static void cmd_led(int argc, char **argv) {
    int ms = 250;
    if (!strcmp(argv[1], "on") || !strcmp(argv[1], "off")) {
        led_blink_ms = 0;
        led_write(!strcmp(argv[1], "on"));
    } else if (!strcmp(argv[1], "blink") && (argc < 3 || (parse_int(argv[2], &ms) && ms >= 20 && ms <= 10000))) {
        led_blink_ms = ms;
        led_next = 0;
    } else {
        printf("usage: led on|off|blink [MS]   ms 20-10000\n");
    }
}

static void cmd_temp(int argc, char **argv) {
    (void)argc; (void)argv;
    adc_select_input(ADC_TEMPERATURE_CHANNEL_NUM);
    busy_wait_us(50);
    float v = (float)adc_read() * 3.3f / 4096.0f;
    printf("%.1f C (chip temperature, only roughly accurate)\n", 27.0f - (v - 0.706f) / 0.001721f);
}

static void cmd_uptime(int argc, char **argv) {
    (void)argc; (void)argv;
    uint32_t s = (uint32_t)(time_us_64() / 1000000);
    printf("up %luh %lum %lus\n", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
}

static void cmd_info(int argc, char **argv) {
    char id[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    pico_get_unique_board_id_string(id, sizeof id);
    printf("board   Raspberry Pi Pico 2 W\n");
    printf("chip    RP2350, %lu MHz\n", (unsigned long)(clock_get_hz(clk_sys) / 1000000));
    printf("memory  520 KB RAM, 4 MB flash\n");
    printf("serial  %s\n", id);
    cmd_uptime(argc, argv);
}

static void cmd_clear(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("\033[2J\033[H");
}

static void cmd_reboot(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("Rebooting, reconnect in a few seconds\n");
    sleep_ms(100);
    watchdog_reboot(0, 0, 10);
    while (true) tight_loop_contents();
}

static void cmd_bootsel(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("Switching to the RP2350 USB drive, copy a .uf2 onto it\n");
    sleep_ms(100);
    reset_usb_boot(0, 0);
}

static void cmd_help(int argc, char **argv);

static const struct {
    const char *name;
    int min_args;
    void (*run)(int, char **);
    const char *usage, *help;
} COMMANDS[] = {
    {"help",    0, cmd_help,    "help",                "show this list"},
    {"pins",    0, cmd_pins,    "pins",                "check every pin for something connected"},
    {"pin",     1, cmd_pin,     "pin N",               "details of one pin and what it can do"},
    {"links",   0, cmd_links,   "links",               "find pins wired to each other"},
    {"i2c",     0, cmd_i2c,     "i2c [SDA SCL]",       "find I2C sensors and displays (default 4 5)"},
    {"adc",     0, cmd_adc,     "adc [N]",             "measure voltage on GP26-GP28"},
    {"get",     1, cmd_get,     "get N",               "read a pin, prints 0 or 1"},
    {"watch",   1, cmd_watch,   "watch N...",          "show pins changing live"},
    {"set",     2, cmd_set,     "set N 0|1",           "drive a pin LOW or HIGH"},
    {"pwm",     2, cmd_pwm,     "pwm N PERCENT [HZ]",  "dim an LED, set a motor speed"},
    {"pull",    2, cmd_pull,    "pull N up|down|off",  "internal resistor, for buttons"},
    {"release", 1, cmd_release, "release N|all",       "stop driving a pin"},
    {"led",     1, cmd_led,     "led on|off|blink [MS]", "the LED on the board"},
    {"temp",    0, cmd_temp,    "temp",                "chip temperature"},
    {"info",    0, cmd_info,    "info",                "about this board"},
    {"uptime",  0, cmd_uptime,  "uptime",              "time since power-on"},
    {"clear",   0, cmd_clear,   "clear",               "clear the screen"},
    {"reboot",  0, cmd_reboot,  "reboot",              "restart the board"},
    {"bootsel", 0, cmd_bootsel, "bootsel",             "load a new program without the button"},
};
#define NCOMMANDS ((int)(sizeof COMMANDS / sizeof COMMANDS[0]))

static void cmd_help(int argc, char **argv) {
    (void)argc; (void)argv;
    for (int i = 0; i < NCOMMANDS; i++) printf("  %-22s %s\n", COMMANDS[i].usage, COMMANDS[i].help);
    printf("Pins are GP numbers: 'set 15 1' means GP15.\n");
}

static void run_line(char *line) {
    char *argv[MAX_ARGS];
    int argc = 0;
    for (char *t = strtok(line, " \t"); t && argc < MAX_ARGS; t = strtok(NULL, " \t")) argv[argc++] = t;
    if (!argc) return;
    for (int i = 0; i < NCOMMANDS; i++) {
        if (strcmp(argv[0], COMMANDS[i].name)) continue;
        if (argc - 1 < COMMANDS[i].min_args) printf("usage: %s\n", COMMANDS[i].usage);
        else COMMANDS[i].run(argc, argv);
        return;
    }
    printf("%s: command not found. Type 'help'.\n", argv[0]);
}

// ---------------------------------------------------------------- line editor

static char history[HISTORY][LINE_MAX_LEN];
static int history_count;

static void prompt(void) { printf("pico:~$ "); }

static void replace_line(char *line, int *len, const char *text) {
    while (*len) { printf("\b \b"); (*len)--; }
    strcpy(line, text);
    *len = (int)strlen(line);
    printf("%s", line);
}

static void complete(char *line, int *len) {
    int hit = -1, hits = 0;
    if (!*len) return;
    for (int i = 0; i < NCOMMANDS; i++)
        if (!strncmp(COMMANDS[i].name, line, (size_t)*len)) { hit = i; hits++; }
    if (hits == 1) {
        char full[LINE_MAX_LEN];
        snprintf(full, sizeof full, "%s ", COMMANDS[hit].name);
        replace_line(line, len, full);
    }
}

// Returns false if the terminal was closed.
static bool read_line(char *line) {
    int len = 0, at = history_count, esc = 0;
    line[0] = 0;
    while (true) {
        int c = wait_key(10000);
        if (c < 0) {
            if (!stdio_usb_connected()) return false;
            continue;
        }
        if (esc == 1) { esc = c == '[' || c == 'O' ? 2 : 0; continue; }
        if (esc == 2) {
            if (c >= '0' && c <= '9') continue;
            esc = 0;
            int oldest = history_count > HISTORY ? history_count - HISTORY : 0;
            if (c == 'A' && at > oldest) replace_line(line, &len, history[--at % HISTORY]);
            if (c == 'B' && at < history_count) {
                at++;
                replace_line(line, &len, at == history_count ? "" : history[at % HISTORY]);
            }
            continue;
        }
        if (c == 27) esc = 1;
        else if (c == '\r' || c == '\n') {
            printf("\n");
            if (len) strcpy(history[history_count++ % HISTORY], line);
            return true;
        } else if (c == CTRL_C) {
            printf("^C\n");
            line[0] = 0;
            return true;
        } else if (c == '\t') complete(line, &len);
        else if (c == 8 || c == 127) {
            if (len) { line[--len] = 0; printf("\b \b"); }
        } else if (c >= 32 && c < 127 && len < LINE_MAX_LEN - 1) {
            line[len++] = (char)c;
            line[len] = 0;
            putchar(c);
        }
        stdio_flush();
    }
}

int main(void) {
    stdio_init_all();
    if (cyw43_arch_init()) return -1;   // the LED is wired to the Wi-Fi chip
    adc_init();
    adc_set_temp_sensor_enabled(true);
    for (int i = 0; i < NPINS; i++) to_input(PINS[i].gp);
    led_write(true);                    // lit = the shell is running

    char line[LINE_MAX_LEN];
    while (true) {
        while (!stdio_usb_connected()) { background(); sleep_ms(20); }
        sleep_ms(200);
        printf("\npicoshell on Raspberry Pi Pico 2 W. Type 'help' for commands.\n");
        do {
            prompt();
            stdio_flush();
            if (!read_line(line)) break;
            run_line(line);
        } while (stdio_usb_connected());
    }
}
