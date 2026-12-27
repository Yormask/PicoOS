// Pretend radios for the PC tests. The network and Bluetooth libraries are the real ones:
// lwIP talks to a virtual network card, BTstack to a virtual Bluetooth chip (Bumble) over TCP.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include "btstack.h"
#include "btstack_run_loop_base.h"
#include "btstack_tlv_flash_bank.h"
#include "ble/le_device_db_tlv.h"
#include "hal_flash_bank_memory.h"
#undef PAGE_SIZE
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/init.h"
#include "lwip/sys.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"
#include "pico/cyw43_arch.h"
#include "os.h"

static void die(const char *what) { perror(what); _exit(3); }
u32_t sys_now(void) { return (u32_t)(hal_now_us() / 1000); }
uint32_t hal_time_ms(void) { return (uint32_t)(hal_now_us() / 1000); }

unsigned int lwip_port_rand(void) { return (unsigned int)rand(); }
sys_prot_t sys_arch_protect(void) { return 0; }
void sys_arch_unprotect(sys_prot_t p) { (void)p; }

// ---- network card
static int tap;

static err_t tap_send(struct netif *n, struct pbuf *p) {
    char frame[1600];
    (void)n;
    u16_t len = pbuf_copy_partial(p, frame, sizeof frame, 0);
    return write(tap, frame, len) == len ? ERR_OK : ERR_IF;
}

static err_t tap_init(struct netif *n) {
    n->name[0] = 'w'; n->name[1] = 'l';
    n->output = etharp_output;
    n->linkoutput = tap_send;
    n->mtu = 1500;
    n->hwaddr_len = 6;
    memcpy(n->hwaddr, "\x02picoo", 6);
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    return ERR_OK;
}

static void tap_open(void) {
    struct ifreq r;
    memset(&r, 0, sizeof r);
    if ((tap = open("/dev/net/tun", O_RDWR | O_NONBLOCK)) < 0) die("/dev/net/tun (run the test as root)");
    strcpy(r.ifr_name, "picoos0");
    r.ifr_flags = IFF_TAP | IFF_NO_PI;
    if (ioctl(tap, TUNSETIFF, &r)) die("TUNSETIFF");
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    a->sin_family = AF_INET;
    inet_pton(AF_INET, "192.168.77.1", &a->sin_addr);
    if (ioctl(s, SIOCSIFADDR, &r)) die("SIOCSIFADDR");
    inet_pton(AF_INET, "255.255.255.0", &a->sin_addr);
    if (ioctl(s, SIOCSIFNETMASK, &r)) die("SIOCSIFNETMASK");
    r.ifr_flags = IFF_UP | IFF_RUNNING;
    if (ioctl(s, SIOCSIFFLAGS, &r)) die("SIOCSIFFLAGS");
    close(s);
}

// ---- Wi-Fi chip
static const struct { const char *name, *password; bool wpa3; int rssi; } NETS[] = {
    {"Far away", "whatever1", false, -88}, {"Home", "secret123", false, -48}, {"New House", "secret456", true, -65},
    {"Cafe", NULL, false, -75}, {"Home", "secret123", false, -80}, {"\033[2JEvil", NULL, false, -90}, {"", NULL, false, -30},
};
cyw43_t cyw43_state;
static bool station;
static int status, result;
static uint64_t result_time, scan_end;
static volatile sig_atomic_t drop;
static void on_drop(int s) { (void)s; drop = 1; }

static void link_set(bool up) {
    struct netif *n = &cyw43_state.netif[0];
    ip4_addr_t ip, mask, gw;
    IP4_ADDR(&ip, 192, 168, 77, up ? 2 : 0);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    IP4_ADDR(&gw, 192, 168, 77, 1);
    if (up) { ip_addr_t dns; ip_addr_copy_from_ip4(dns, gw); dns_setserver(0, &dns); }
    if (up) { netif_set_addr(n, &ip, &mask, &gw); netif_set_link_up(n); netif_set_up(n); }
    else { netif_set_link_down(n); netif_set_down(n); }
}
void cyw43_arch_enable_sta_mode(void) { station = true; status = 0; }
void cyw43_arch_disable_sta_mode(void) { station = false; status = 0; result_time = 0; link_set(false); }
int cyw43_arch_wifi_connect_async(const char *ssid, const char *pw, uint32_t auth) {
    if (!station) return -1;
    status = CYW43_LINK_JOIN;
    result = CYW43_LINK_NONET;
    result_time = hal_now_us() + 200000;
    for (unsigned i = 0; i < sizeof NETS / sizeof NETS[0]; i++) {
        if (strcmp(NETS[i].name, ssid)) continue;
        bool type_ok = !NETS[i].password ? auth == CYW43_AUTH_OPEN
                     : auth == (NETS[i].wpa3 ? CYW43_AUTH_WPA3_WPA2_AES_PSK : CYW43_AUTH_WPA2_MIXED_PSK);
        result = !type_ok ? CYW43_LINK_FAIL : NETS[i].password && strcmp(pw ? pw : "", NETS[i].password) ? CYW43_LINK_BADAUTH : CYW43_LINK_UP;
        break;
    }
    return 0;
}
int cyw43_tcpip_link_status(cyw43_t *c, int itf) { (void)c; (void)itf; return status; }
int cyw43_wifi_scan(cyw43_t *c, cyw43_wifi_scan_options_t *o, void *env, int (*cb)(void *, const cyw43_ev_scan_result_t *)) {
    (void)c; (void)o;
    if (!station) return -1;
    for (int again = 0; again < 2; again++)
        for (unsigned i = 0; i < sizeof NETS / sizeof NETS[0]; i++) {
            cyw43_ev_scan_result_t r = {.ssid_len = (uint8_t)strlen(NETS[i].name), .auth_mode = NETS[i].password ? 5 : 0, .rssi = (int16_t)NETS[i].rssi};
            memset(r.ssid, 'X', sizeof r.ssid);     // not 0-terminated, as on the real chip
            memcpy(r.ssid, NETS[i].name, r.ssid_len);
            cb(env, &r);
        }
    scan_end = hal_now_us() + 200000;
    return 0;
}
bool cyw43_wifi_scan_active(cyw43_t *c) { (void)c; return hal_now_us() < scan_end; }
int cyw43_wifi_get_rssi(cyw43_t *c, int32_t *rssi) { (void)c; *rssi = -48; return 0; }

static void wifi_poll(void) {
    if (result_time && hal_now_us() >= result_time) {
        result_time = 0;
        status = result;
        link_set(status == CYW43_LINK_UP);
    }
    if (drop) { drop = 0; status = CYW43_LINK_DOWN; link_set(false); }
    char frame[1600];
    ssize_t n;
    while ((n = read(tap, frame, sizeof frame)) > 0) {
        struct pbuf *p = status == CYW43_LINK_UP ? pbuf_alloc(PBUF_RAW, (u16_t)n, PBUF_POOL) : NULL;
        if (!p) continue;
        pbuf_take(p, frame, (u16_t)n);
        if (cyw43_state.netif[0].input(p, &cyw43_state.netif[0]) != ERR_OK) pbuf_free(p);
    }
    sys_check_timeouts();
}

// ---- Bluetooth chip: HCI packets over TCP
static int hci = -1;
static uint8_t packet[2048];
static int got;
static void (*packet_handler)(uint8_t, uint8_t *, uint16_t);

static int hci_open(void) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(getenv("PICOOS_HCI") ? getenv("PICOOS_HCI") : "1"))};
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    hci = socket(AF_INET, SOCK_STREAM, 0);
    got = 0;
    if (connect(hci, (struct sockaddr *)&a, sizeof a)) { close(hci); hci = -1; return -1; }
    fcntl(hci, F_SETFL, O_NONBLOCK);
    return 0;
}
static int hci_shut(void) { if (hci >= 0) close(hci); hci = -1; return 0; }
static void hci_set_handler(void (*h)(uint8_t, uint8_t *, uint16_t)) { packet_handler = h; }
static bool hci_sent;
static int hci_can_send(uint8_t type) { (void)type; return !hci_sent; }
static int hci_send(uint8_t type, uint8_t *data, int size) {
    uint8_t buf[2048];
    buf[0] = type;
    memcpy(buf + 1, data, (size_t)size);
    if (hci < 0 || write(hci, buf, (size_t)size + 1) != size + 1) return -1;
    hci_sent = true;
    return 0;
}
static const hci_transport_t TRANSPORT = {.name = "tcp", .open = hci_open, .close = hci_shut,
    .register_packet_handler = hci_set_handler, .can_send_packet_now = hci_can_send, .send_packet = hci_send};

static void bluetooth_poll(void) {
    if (hci_sent) {
        static const uint8_t SENT[] = {HCI_EVENT_TRANSPORT_PACKET_SENT, 0};
        hci_sent = false;
        packet_handler(HCI_EVENT_PACKET, (uint8_t *)SENT, sizeof SENT);
    }
    while (hci >= 0) {
        int head = !got ? 1 : packet[0] == HCI_EVENT_PACKET ? 3 : 5;
        int want = got < head ? head : head + (packet[0] == HCI_EVENT_PACKET ? packet[2] : little_endian_read_16(packet, 3));
        if (got == want && got > 1) {
            got = 0;
            packet_handler(packet[0], packet + 1, (uint16_t)(want - 1));
            continue;
        }
        ssize_t n = read(hci, packet + got, (size_t)(want - got));
        if (n <= 0) break;
        got += (int)n;
    }
    btstack_run_loop_base_process_timers(hal_time_ms());
    btstack_run_loop_base_execute_callbacks();
}
static void loop_set_timer(btstack_timer_source_t *t, uint32_t ms) { t->timeout = hal_time_ms() + ms; }
static void loop_none(void) {}
static const btstack_run_loop_t LOOP = {
    .init = btstack_run_loop_base_init, .add_data_source = btstack_run_loop_base_add_data_source,
    .remove_data_source = btstack_run_loop_base_remove_data_source, .set_timer = loop_set_timer,
    .add_timer = btstack_run_loop_base_add_timer, .remove_timer = btstack_run_loop_base_remove_timer,
    .execute = loop_none, .get_time_ms = hal_time_ms, .execute_on_main_thread = btstack_run_loop_base_add_callback,
};

static uint8_t keys[8192];      // the flash for pairing keys, kept in a file between runs
static char keys_file[300];
static void save_keys(void) {
    FILE *f = fopen(keys_file, "wb");
    if (f) { fwrite(keys, sizeof keys, 1, f); fclose(f); }
}

void radio_poll(void) { wifi_poll(); bluetooth_poll(); }

void radio_start(void) {
    ip4_addr_t none = {0};
    signal(SIGUSR1, on_drop);       // kill -USR1: the Wi-Fi network disappears
    tap_open();
    lwip_init();
    netif_add(&cyw43_state.netif[0], &none, &none, &none, NULL, tap_init, ethernet_input);
    netif_set_default(&cyw43_state.netif[0]);

    static hal_flash_bank_memory_t memory;
    static btstack_tlv_flash_bank_t tlv;
    btstack_memory_init();
    btstack_run_loop_init(&LOOP);
    hci_init(&TRANSPORT, NULL);
    static bd_addr_t address = {0xC0, 0, 0, 0, 0, 1};   // Bumble only passes on data from "random" addresses
    gap_random_address_set(address);
    const hal_flash_bank_t *bank = hal_flash_bank_memory_init_instance(&memory, keys, sizeof keys);
    memset(keys, 0xff, sizeof keys);
    snprintf(keys_file, sizeof keys_file, "%s.keys", getenv("PICOOS_DISK"));
    FILE *f = fopen(keys_file, "rb");
    if (f) { if (!fread(keys, sizeof keys, 1, f)) die("keys"); fclose(f); }
    atexit(save_keys);
    const btstack_tlv_t *t = btstack_tlv_flash_bank_init_instance(&tlv, bank, &memory);
    btstack_tlv_set_instance(t, &tlv);
    le_device_db_tlv_configure(t, &tlv);
}
