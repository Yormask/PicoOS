// web: a small web page that controls the LED on the board.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lwip/ip.h"
#include "lwip/tcp.h"
#include "os.h"

#define MAX_CLIENTS 6
#define REQUEST_MAX 1536

static const char PAGE[] =
"<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>picoos</title><style>"
":root{color-scheme:light dark}body{font:18px system-ui,sans-serif;max-width:22rem;margin:2rem auto;padding:0 1rem}"
"h1{font-size:1.5rem}#led{display:inline-block;width:.8em;height:.8em;border-radius:50%;background:#8886;margin-right:.5em}"
"#led.on{background:#2c5;box-shadow:0 0 .6em #2c5}button{font:inherit;width:100%;padding:.8em;margin:.3em 0;"
"border:1px solid #8888;border-radius:.6em;background:#8882;color:inherit}button:active{background:#8885}"
"p{color:#888}</style>"
"<h1><span id=led></span>Pico LED: <span id=now>...</span></h1>"
"<button data-do=on>On</button><button data-do=off>Off</button><button data-do=blink>Blink</button>"
"<p id=info role=status></p><script>"
"const $=i=>document.getElementById(i);"
"function show(s){$('led').className=s.led||s.blink?'on':'';$('now').textContent=s.blink?'blinking':s.led?'on':'off';"
"$('info').textContent='Chip '+s.temp.toFixed(1)+' \\u00b0C, on for '+Math.floor(s.up/60)+' min'}"
"async function ask(path,how){try{const r=await fetch(path,how);if(!r.ok)throw 0;show(await r.json())}"
"catch(e){$('info').textContent='The Pico does not answer'}}"
"document.querySelectorAll('button').forEach(b=>b.onclick=()=>ask('/led/'+b.dataset.do,{method:'POST',headers:{'X-PicoOS':'1'}}));"
"ask('/state');setInterval(()=>document.hidden||ask('/state'),3000)</script></html>";

typedef struct { int len, quiet; char text[REQUEST_MAX + 1]; } client_t;
static struct tcp_pcb *listener;
static int clients;

static bool has_header(const char *request, const char *name) {
    size_t n = strlen(name);
    for (const char *p = strstr(request, "\r\n"); p; p = strstr(p, "\r\n")) {
        p += 2;
        size_t i = 0;
        while (i < n && tolower((unsigned char)p[i]) == name[i]) i++;
        if (i == n && p[n] == ':') return true;
    }
    return false;
}

// Works out the answer. The LED is only changed by POST with our own header, which
// other web sites open in your browser are not able to send here.
static const char *answer(const char *request, const char **type, char *body, int size) {
    *type = "text/plain";
    body[0] = 0;
    bool get = !strncmp(request, "GET ", 4), post = !strncmp(request, "POST ", 5);
    if (!get && !post) return "405 Method Not Allowed";
    char path[24];
    const char *p = request + (get ? 4 : 5);
    size_t n = strcspn(p, " ?\r");
    if (n >= sizeof path) return "404 Not Found";
    memcpy(path, p, n);
    path[n] = 0;
    if (get && !strcmp(path, "/")) { *type = "text/html"; return "200 OK"; }
    if (!strncmp(path, "/led/", 5)) {
        if (!post) return "405 Method Not Allowed";
        if (!has_header(request, "x-picoos")) return "403 Forbidden";
        if (!strcmp(path + 5, "on")) led_set(true);
        else if (!strcmp(path + 5, "off")) led_set(false);
        else if (!strcmp(path + 5, "blink")) led_blink(250);
        else return "404 Not Found";
    } else if (!get || strcmp(path, "/state")) {
        return "404 Not Found";
    }
    bool on;
    int blink;
    led_get(&on, &blink);
    *type = "application/json";
    snprintf(body, (size_t)size, "{\"led\":%s,\"blink\":%d,\"temp\":%.1f,\"up\":%lu}", on ? "true" : "false", blink,
             (double)chip_temp(), (unsigned long)(hal_now_us() / 1000000));
    return "200 OK";
}

static void let_go(struct tcp_pcb *pcb, client_t *c) {
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    if (c) { free(c); clients--; }
}

static err_t hang_up(struct tcp_pcb *pcb, client_t *c) {
    let_go(pcb, c);
    if (tcp_close(pcb) == ERR_OK) return ERR_OK;
    tcp_abort(pcb);
    return ERR_ABRT;
}

static err_t on_data(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t e) {
    client_t *c = arg;
    (void)e;
    if (!p) return hang_up(pcb, c);         // the browser closed it
    u16_t n = pbuf_copy_partial(p, c->text + c->len, (u16_t)(REQUEST_MAX - c->len), 0);
    c->len += n;
    c->text[c->len] = 0;
    c->quiet = 0;
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    bool complete = strstr(c->text, "\r\n\r\n") != NULL;
    if (!complete && c->len < REQUEST_MAX) return ERR_OK;

    char head[200], body[100];
    const char *type = "text/plain";
    const char *status = complete ? answer(c->text, &type, body, sizeof body) : (body[0] = 0, "431 Request Header Fields Too Large");
    bool page = !strcmp(type, "text/html");
    int size = page ? (int)sizeof PAGE - 1 : (int)strlen(body);
    int h = snprintf(head, sizeof head,
        "HTTP/1.1 %s\r\nContent-Type: %s; charset=utf-8\r\nContent-Length: %d\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n", status, type, size);
    e = tcp_write(pcb, head, (u16_t)h, TCP_WRITE_FLAG_COPY);
    if (!e && size) e = tcp_write(pcb, page ? PAGE : body, (u16_t)size, page ? 0 : TCP_WRITE_FLAG_COPY);
    if (e) { let_go(pcb, c); tcp_abort(pcb); return ERR_ABRT; }
    return hang_up(pcb, c);                 // what is written still gets sent
}

static void on_error(void *arg, err_t e) {  // the connection is already gone
    (void)e;
    if (arg) { free(arg); clients--; }
}

static err_t on_quiet(void *arg, struct tcp_pcb *pcb) {
    client_t *c = arg;
    if (++c->quiet < 5) return ERR_OK;      // connected 5 seconds ago and said nothing
    let_go(pcb, c);
    tcp_abort(pcb);
    return ERR_ABRT;
}

static err_t on_client(void *arg, struct tcp_pcb *pcb, err_t e) {
    (void)arg;
    if (e || !pcb) return ERR_VAL;
    client_t *c = clients < MAX_CLIENTS ? calloc(1, sizeof *c) : NULL;
    if (!c) { tcp_abort(pcb); return ERR_ABRT; }
    clients++;
    tcp_arg(pcb, c);
    tcp_recv(pcb, on_data);
    tcp_err(pcb, on_error);
    tcp_poll(pcb, on_quiet, 2);             // every second
    return ERR_OK;
}

static bool start(void) {
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb) return false;
    ip_set_option(pcb, SOF_REUSEADDR);
    if (tcp_bind(pcb, IP_ANY_TYPE, 80) != ERR_OK) { tcp_close(pcb); return false; }
    listener = tcp_listen_with_backlog(pcb, MAX_CLIENTS);
    if (!listener) { tcp_close(pcb); return false; }
    tcp_accept(listener, on_client);
    return true;
}

bool web_is_on(void) { return listener != NULL; }

void cmd_web(int argc, char **argv) {
    bool on = argc > 1 && !strcmp(argv[1], "on"), off = argc > 1 && !strcmp(argv[1], "off");
    if (!hal_radio()) return;
    if (argc > 1 && !on && !off) { err("usage: web on|off\n"); return; }
    if (on && !listener && !start()) { err("The web page did not start\n"); return; }
    if (off && listener) { tcp_close(listener); listener = NULL; }
    if (off) say("The web page is off\n");
    else if (argc > 1 || listener) {
        const char *address = wifi_address();
        if (address) say("Open http://%s on a phone or PC on the same Wi-Fi.\nEveryone on that network can use it.\n", address);
        else say("The web page is on, but Wi-Fi is not connected yet. See 'wifi'.\n");
    } else say("The web page is off. 'web on' starts it.\n");
}
