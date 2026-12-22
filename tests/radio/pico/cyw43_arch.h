// A pretend Wi-Fi chip for the PC tests: just the parts of the SDK that wifi.c uses.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lwip/netif.h"
#include "lwip/ip4_addr.h"
enum { CYW43_ITF_STA = 0 };
enum { CYW43_LINK_DOWN = 0, CYW43_LINK_JOIN = 1, CYW43_LINK_NOIP = 2, CYW43_LINK_UP = 3,
       CYW43_LINK_FAIL = -1, CYW43_LINK_NONET = -2, CYW43_LINK_BADAUTH = -3 };
#define CYW43_AUTH_OPEN 0
#define CYW43_AUTH_WPA2_MIXED_PSK 0x00400006
#define CYW43_AUTH_WPA3_WPA2_AES_PSK 0x01400004
typedef struct { struct netif netif[1]; } cyw43_t;
typedef struct { int unused; } cyw43_wifi_scan_options_t;
typedef struct { uint8_t ssid_len, ssid[32], auth_mode; int16_t rssi; } cyw43_ev_scan_result_t;
extern cyw43_t cyw43_state;
void cyw43_arch_enable_sta_mode(void);
void cyw43_arch_disable_sta_mode(void);
int cyw43_arch_wifi_connect_async(const char *ssid, const char *pw, uint32_t auth);
int cyw43_tcpip_link_status(cyw43_t *self, int itf);
int cyw43_wifi_scan(cyw43_t *self, cyw43_wifi_scan_options_t *o, void *env, int (*cb)(void *, const cyw43_ev_scan_result_t *));
bool cyw43_wifi_scan_active(cyw43_t *self);
int cyw43_wifi_get_rssi(cyw43_t *self, int32_t *rssi);
