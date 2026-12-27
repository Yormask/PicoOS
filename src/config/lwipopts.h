// Settings for lwIP, the network library.
#pragma once
#define NO_SYS                      1
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0
#define MEM_LIBC_MALLOC             1
#if PICO_ON_DEVICE
#define MEM_ALIGNMENT               4
#else
#define MEM_ALIGNMENT               8           // the PC tests are 64-bit
#endif
#define MEMP_NUM_TCP_PCB            12
#define MEMP_NUM_TCP_SEG            32
#define MEMP_NUM_ARP_QUEUE          10
#define PBUF_POOL_SIZE              24
#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_ICMP                   1
#define LWIP_RAW                    1
#define LWIP_IPV4                   1
#define LWIP_TCP                    1
#define LWIP_UDP                    1
#define LWIP_DHCP                   1
#define LWIP_DNS                    1
#define TCP_MSS                     1460
#define TCP_WND                     (8 * TCP_MSS)
#define TCP_SND_BUF                 (8 * TCP_MSS)
#define TCP_SND_QUEUELEN            ((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define TCP_LISTEN_BACKLOG          1
#define SO_REUSE                    1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_TX_SINGLE_PBUF   1
#define LWIP_CHKSUM_ALGORITHM       3
#define DHCP_DOES_ARP_CHECK         0
#define LWIP_DHCP_DOES_ACD_CHECK    0
#define LWIP_STATS                  0

// The internet clock (SNTP)
#include <stdint.h>
void clock_set(uint32_t seconds, uint32_t us);
void clock_get(uint32_t *seconds, uint32_t *us);
#define LWIP_DHCP_GET_NTP_SRV       0
#define SNTP_SERVER_DNS             1
#define SNTP_STARTUP_DELAY          0
#define SNTP_CHECK_RESPONSE         2       // only accept answers to our own question
#define SNTP_UPDATE_DELAY           3600000
#define SNTP_SET_SYSTEM_TIME_US(s, us)  clock_set(s, us)
#define SNTP_GET_SYSTEM_TIME(s, us)     do { uint32_t s_, u_; clock_get(&s_, &u_); (s) = s_; (us) = u_; } while (0)
#define MEMP_NUM_SYS_TIMEOUT        (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 2)
