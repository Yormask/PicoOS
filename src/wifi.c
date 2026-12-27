// wifi: scan, join and stay connected.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/cyw43_arch.h"
#include "lwip/apps/sntp.h"
#include "os.h"

#define SAVED "/wifi.cfg"       // two lines: name and password
#define MAX_FOUND 24

static enum { OFF, TRYING, CONNECTED } state;
static char name[33], password[65];
static uint64_t next_try;
static bool judged;             // has this try already failed?
static int tries, failures;
static bool wrong_password;

const char *wifi_address(void) {
    return state == CONNECTED ? ip4addr_ntoa(netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA])) : NULL;
}

static void attempt(void) {
    // Most networks speak WPA2. The second try is for those that want WPA3.
    uint32_t type = !*password ? CYW43_AUTH_OPEN
                  : tries % 2 ? CYW43_AUTH_WPA3_WPA2_AES_PSK : CYW43_AUTH_WPA2_MIXED_PSK;
    tries++;
    judged = cyw43_arch_wifi_connect_async(name, *password ? password : NULL, type) != 0;
    if (judged) failures++;
    next_try = hal_now_us() + (judged ? 5000000 : 20000000);
}

static void turn_off(void) {
    if (state != OFF) cyw43_arch_disable_sta_mode();
    state = OFF;
}

static void connect(void) {
    turn_off();
    cyw43_arch_enable_sta_mode();
    state = TRYING;
    tries = failures = 0;
    wrong_password = false;
    attempt();
}

void wifi_background(void) {
    if (state == OFF) return;
    uint64_t now = hal_now_us();
    int status = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (status == CYW43_LINK_UP) {
        if (state != CONNECTED) {
            state = CONNECTED;
            notice("Wi-Fi: connected to %s, address %s\n", name, wifi_address());
            // Ask an internet clock now, and then every hour. The answer goes to clock_set().
            sntp_stop();
            sntp_setoperatingmode(SNTP_OPMODE_POLL);
            sntp_setservername(0, "pool.ntp.org");
            sntp_init();
        }
        return;
    }
    if (state == CONNECTED) {
        state = TRYING;
        judged = true;
        tries = 0;
        next_try = now + 2000000;
        notice("Wi-Fi: lost %s, trying to get it back\n", name);
    }
    if (!judged && (status < 0 || status == CYW43_LINK_DOWN)) {
        judged = true;
        failures++;
        if (status == CYW43_LINK_BADAUTH) wrong_password = true;
        // Be quick at first, then give the network some rest.
        uint64_t soon = now + (failures < 4 ? 1000000 : 15000000);
        if (soon < next_try || failures >= 4) next_try = soon;
    }
    if (now >= next_try) {
        if (!judged) failures++;        // it took too long
        attempt();
    }
}

static bool load(void) {
    struct lfs_info info;
    int len;
    if (!fs_ready || lfs_stat(&lfs, SAVED, &info)) return false;
    char *text = fs_load(SAVED, 200, &len);
    if (!text) return false;
    char *second = strchr(text, '\n');
    if (second) *second++ = 0;
    if (second) second[strcspn(second, "\n")] = 0;
    bool ok = second && *text && strlen(text) < sizeof name && strlen(second) < sizeof password;
    if (ok) { strcpy(name, text); strcpy(password, second); }
    free(text);
    return ok;
}

void wifi_start(void) {
    if (load()) connect();
}

// ---------------------------------------------------------------- commands

static struct { char name[33]; int rssi; bool locked; } found[MAX_FOUND];
static int nfound;

static int on_result(void *env, const cyw43_ev_scan_result_t *r) {
    (void)env;
    char text[33];
    int len = r->ssid_len < 32 ? r->ssid_len : 32;
    memcpy(text, r->ssid, (size_t)len);
    text[len] = 0;
    // A network can have any name, so don't let it send control codes to the terminal.
    for (char *p = text; *p; p++) if ((unsigned char)*p < 32 || *p == 127) *p = '?';
    if (!*text) return 0;
    int i = 0;
    while (i < nfound && strcmp(found[i].name, text)) i++;
    if (i == nfound) {
        if (nfound == MAX_FOUND) return 0;
        strcpy(found[nfound++].name, text);
        found[i].rssi = -1000;
    }
    if (r->rssi > found[i].rssi) found[i].rssi = r->rssi;
    found[i].locked = r->auth_mode != 0;
    return 0;
}

static const char *quality(int rssi) {
    return rssi >= -60 ? "strong" : rssi >= -72 ? "good" : rssi >= -82 ? "weak" : "very weak";
}

static void scan(void) {
    cyw43_wifi_scan_options_t options = {0};
    bool was_off = state == OFF;
    if (was_off) cyw43_arch_enable_sta_mode();
    nfound = 0;
    int e = cyw43_wifi_scan(&cyw43_state, &options, NULL, on_result);
    if (!e) {
        say("Looking for networks...\n");
        uint64_t end = hal_now_us() + 15000000;
        while (cyw43_wifi_scan_active(&cyw43_state) && hal_now_us() < end && pause_ms(50)) {}
    }
    if (was_off) cyw43_arch_disable_sta_mode();
    if (e) { err("The scan did not start. Try again in a moment.\n"); return; }
    if (stopped()) return;
    for (int n = 0; n < nfound; n++) {      // strongest first
        int best = 0;
        for (int i = 1; i < nfound; i++) if (found[i].rssi > found[best].rssi) best = i;
        out("%-32s  %-9s  %s\n", found[best].name, quality(found[best].rssi), found[best].locked ? "password" : "open");
        found[best].rssi = -2000;
    }
    if (!nfound) out("No networks found. The Pico only sees 2.4 GHz networks.\n");
}

static void join(int argc, char **argv) {
    char wanted[33] = "", secret[65], file[110];
    if (!at_keyboard()) { err("Type 'wifi join' over USB: it asks for the password.\n"); return; }
    for (int i = 2; i < argc; i++) {        // so names with spaces work without quotes
        size_t n = strlen(wanted);
        if (n + strlen(argv[i]) + (i > 2) >= sizeof wanted) { err("That name is too long\n"); return; }
        if (i > 2) wanted[n++] = ' ';
        strcpy(wanted + n, argv[i]);
    }
    if (!*wanted) { err("usage: wifi join NAME\n"); return; }
    if (!read_secret("Password (just Enter if it has none): ", secret, sizeof secret)) return;
    if (*secret && strlen(secret) < 8) { err("Wi-Fi passwords have at least 8 characters\n"); return; }

    strcpy(name, wanted);
    strcpy(password, secret);
    memset(secret, 0, sizeof secret);
    connect();
    say("Connecting to %s...\n", name);
    while (state != CONNECTED && failures < (*password ? 3 : 2) && pause_ms(50)) {}
    if (state == CONNECTED) {
        int n = snprintf(file, sizeof file, "%s\n%s\n", name, password);
        if (!fs_save(SAVED, file, n)) err("Connected, but I could not save the password. Is the disk full?\n");
        return;                             // the notice shows the address
    }
    turn_off();
    if (!stopped())
        err(wrong_password ? "Could not connect. Is the password right?\n"
                           : "Could not connect. Check the name with 'wifi scan'. 5 GHz networks don't work.\n");
    if (load()) connect();                  // back to the network that worked before
}

static void cmd_wifi(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    int32_t rssi = 0;
    if (!hal_radio()) return;
    if (!*what) {
        if (state == CONNECTED) {
            cyw43_wifi_get_rssi(&cyw43_state, &rssi);
            out("connected to %s\naddress %s\nsignal  %s (%ld dBm)\n", name, wifi_address(), quality((int)rssi), (long)rssi);
        } else if (state == TRYING) {
            out("trying to connect to %s\n", name);
        } else {
            out("off. Try 'wifi scan', then 'wifi join NAME'.\n");
        }
    } else if (!strcmp(what, "scan")) scan();
    else if (!strcmp(what, "join")) join(argc, argv);
    else if (!strcmp(what, "on")) {
        if (state != OFF) say("Wi-Fi is already on\n");
        else if (load()) connect();
        else err("No saved network. Use 'wifi join NAME'.\n");
    } else if (!strcmp(what, "off")) {
        turn_off();
        say("Wi-Fi is off until the next start or 'wifi on'\n");
    } else if (!strcmp(what, "forget")) {
        turn_off();
        memset(password, 0, sizeof password);
        if (fs_ready) lfs_remove(&lfs, SAVED);
        say("Forgot the network and its password\n");
    } else {
        err("usage: wifi [scan|join NAME|on|off|forget]\n");
    }
}

void wifi_status(char *text, int size) {
    int32_t rssi = 0;
    if (state == CONNECTED) {
        cyw43_wifi_get_rssi(&cyw43_state, &rssi);
        snprintf(text, (size_t)size, "connected to %s, %s, signal %s", name, wifi_address(), quality((int)rssi));
    } else if (state == TRYING) {
        snprintf(text, (size_t)size, "trying to connect to %s", name);
    } else {
        snprintf(text, (size_t)size, "off");
    }
}

static const command_t RADIO_CMDS[] = {
    {"wifi", 0, 0, NO_JOB, cmd_wifi, "wifi [scan|join NAME|on|off|forget]", "Wi-Fi, alone it shows the status"},
    {"web",  0, 0, NO_JOB, cmd_web,  "web on|off",           "web page that controls the LED"},
    {"bt",   0, 0, NO_JOB, cmd_bt,   "bt on|off|yes|no|forget", "type commands from a phone over Bluetooth"},
};
const group_t RADIO_GROUP = GROUP("WIRELESS", RADIO_CMDS);
