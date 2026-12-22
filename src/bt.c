// bt: type commands from a phone, with any app that has a "UART" or "terminal" screen.
#include <stdio.h>
#include <string.h>
#include "btstack.h"
#include "bt.h"                 // made from bt.gatt
#include "os.h"

#define FROM_PHONE ATT_CHARACTERISTIC_6E400002_B5A3_F393_E0A9_E50E24DCCA9E_01_VALUE_HANDLE
#define TO_PHONE   ATT_CHARACTERISTIC_6E400003_B5A3_F393_E0A9_E50E24DCCA9E_01_VALUE_HANDLE
#define SUBSCRIBE  ATT_CHARACTERISTIC_6E400003_B5A3_F393_E0A9_E50E24DCCA9E_01_CLIENT_CONFIGURATION_HANDLE

static const uint8_t ADVERT[] = {
    2, BLUETOOTH_DATA_TYPE_FLAGS, 0x06,
    7, BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME, 'p', 'i', 'c', 'o', 'o', 's',
    17, BLUETOOTH_DATA_TYPE_COMPLETE_LIST_OF_128_BIT_SERVICE_CLASS_UUIDS,
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e,
};

static bool ready, working;
static hci_con_handle_t phone = HCI_CON_HANDLE_INVALID;
static bool subscribed, greet, busy, stop;
static btstack_packet_callback_registration_t hci_events, sm_events;
static btstack_timer_source_t patience;

static char in[512], outgoing[4096];    // typed on the phone / waiting to be sent to it
static int in_len, out_len;
static uint64_t in_time;

static bool connected(void) { return phone != HCI_CON_HANDLE_INVALID; }

// Was this phone paired with the code from our screen?
static bool trusted(void) {
    return connected() && gap_authenticated(phone) && gap_encryption_key_size(phone) == 16;
}

// ---------------------------------------------------------------- called by the Bluetooth library

static void out_of_patience(btstack_timer_source_t *t) {
    (void)t;
    if (connected() && !trusted()) gap_disconnect(phone);   // don't let a stranger keep us busy
}

static void send_some(void) {
    int n = att_server_get_mtu(phone) - 3;
    if (n > out_len) n = out_len;
    if (!subscribed || !trusted() || n <= 0) return;
    if (att_server_notify(phone, TO_PHONE, (uint8_t *)outgoing, (uint16_t)n) == 0) {
        out_len -= n;
        memmove(outgoing, outgoing + n, (size_t)out_len);
    }
    if (out_len) att_server_request_can_send_now_event(phone);
}

static void on_event(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
        case BTSTACK_EVENT_STATE:
            working = btstack_event_state_get_state(packet) == HCI_STATE_WORKING;
            break;
        case ATT_EVENT_CONNECTED:
            phone = att_event_connected_get_handle(packet);
            subscribed = greet = stop = false;
            in_len = out_len = 0;
            btstack_run_loop_remove_timer(&patience);
            btstack_run_loop_set_timer(&patience, 60000);
            btstack_run_loop_set_timer_handler(&patience, out_of_patience);
            btstack_run_loop_add_timer(&patience);
            // No pairing request from us: we refuse the first access, and then phones start
            // pairing by themselves. iPhones don't like it the other way round.
            break;
        case ATT_EVENT_DISCONNECTED:
            if (trusted() || subscribed) notice("Bluetooth: the phone disconnected\n");
            phone = HCI_CON_HANDLE_INVALID;
            subscribed = greet = false;
            in_len = out_len = 0;
            btstack_run_loop_remove_timer(&patience);
            break;
        case ATT_EVENT_CAN_SEND_NOW:
            send_some();
            break;
        case SM_EVENT_JUST_WORKS_REQUEST:   // pairing without a code: no
            sm_bonding_decline(sm_event_just_works_request_get_handle(packet));
            break;
        case SM_EVENT_PASSKEY_DISPLAY_NUMBER:
            notice("Bluetooth: to pair, type %06lu on the phone\n",
                   (unsigned long)sm_event_passkey_display_number_get_passkey(packet));
            break;
        case SM_EVENT_PAIRING_COMPLETE:
            if (sm_event_pairing_complete_get_status(packet) == ERROR_CODE_SUCCESS) {
                notice("Bluetooth: phone paired\n");
            } else {
                notice("Bluetooth: pairing failed\n");
                gap_disconnect(sm_event_pairing_complete_get_handle(packet));
            }
            break;
    }
}

static uint16_t on_read(hci_con_handle_t handle, uint16_t attribute, uint16_t offset, uint8_t *buf, uint16_t size) {
    (void)handle;
    if (attribute == SUBSCRIBE) return att_read_callback_handle_little_endian_16(subscribed, offset, buf, size);
    return 0;
}

static int on_write(hci_con_handle_t handle, uint16_t attribute, uint16_t mode, uint16_t offset, uint8_t *data, uint16_t size) {
    (void)handle; (void)offset;
    if (mode != ATT_TRANSACTION_MODE_NONE) return mode == ATT_TRANSACTION_MODE_ACTIVE ? ATT_ERROR_REQUEST_NOT_SUPPORTED : 0;
    if (attribute != FROM_PHONE && attribute != SUBSCRIBE) return 0;
    if (!trusted()) return ATT_ERROR_INSUFFICIENT_AUTHENTICATION;
    if (attribute == SUBSCRIBE) {
        bool now = size >= 2 && (little_endian_read_16(data, 0) & GATT_CLIENT_CHARACTERISTICS_CONFIGURATION_NOTIFICATION);
        if (now && !subscribed) greet = true;
        subscribed = now;
        return 0;
    }
    if (busy && size >= 4 && !memcmp(data, "stop", 4)) { stop = true; return 0; }
    for (int i = 0; i < size; i++) {
        if (data[i] == CTRL('C')) { stop = busy; in_len = 0; }
        else if (in_len < (int)sizeof in) in[in_len++] = (char)data[i];
    }
    in_time = hal_now_us();
    return 0;
}

// ---------------------------------------------------------------- called by the shell

bool bt_stop(void) { return stop || !connected(); }

static void put(const char *s, int len) {
    while (len) {
        if (!connected() || !subscribed) return;
        int n = (int)sizeof outgoing - out_len;
        if (n > len) n = len;
        memcpy(outgoing + out_len, s, (size_t)n);
        out_len += n;
        s += n;
        len -= n;
        if (out_len) att_server_request_can_send_now_event(phone);
        // Full: wait for the phone, but not forever.
        uint64_t end = hal_now_us() + 3000000;
        while (len && out_len == (int)sizeof outgoing && connected() && !stop) {
            hal_background();
            if (hal_now_us() > end) { stop = true; return; }
        }
        if (stop) return;
    }
}

void bt_write(const char *s, int len) {
    for (int i = 0, from = 0; i <= len; i++) {
        if (i < len && s[i] != '\n') continue;
        put(s + from, i - from);
        if (i < len) put("\r\n", 2);
        from = i + 1;
    }
}

static void prompt(void) {
    bt_write(cwd, (int)strlen(cwd));
    bt_write("$ ", 2);
}

// Apps end a line with Enter or with nothing at all, so a short silence also counts.
bool bt_next_command(char *text, int size) {
    if (!connected()) return false;
    if (greet) {
        greet = stop = false;
        bt_write("picoos. Type help for commands, stop to stop one.\n", 50);
        prompt();
    }
    while (in_len && (in[0] == '\r' || in[0] == '\n')) memmove(in, in + 1, (size_t)--in_len);
    int n = 0;
    while (n < in_len && in[n] != '\r' && in[n] != '\n') n++;
    if (!in_len || (n == in_len && n < (int)sizeof in && hal_now_us() - in_time < 300000)) return false;
    snprintf(text, (size_t)size, "%.*s", n, in);
    in_len -= n;
    memmove(in, in + n, (size_t)in_len);
    busy = true;
    stop = false;
    return true;
}

void bt_done(void) {
    if (stop) { stop = false; bt_write("stopped\n", 8); }
    busy = false;
    prompt();
}

static void setup(void) {
    if (ready) return;
    ready = true;
    l2cap_init();
    sm_init();
    sm_set_io_capabilities(IO_CAPABILITY_DISPLAY_ONLY);
    sm_set_authentication_requirements(SM_AUTHREQ_SECURE_CONNECTION | SM_AUTHREQ_MITM_PROTECTION | SM_AUTHREQ_BONDING);
    sm_set_secure_connections_only_mode(true);
    att_server_init(profile_data, on_read, on_write);
    hci_events.callback = sm_events.callback = on_event;
    hci_add_event_handler(&hci_events);
    sm_add_event_handler(&sm_events);
    att_server_register_packet_handler(on_event);
    bd_addr_t none = {0};
    gap_advertisements_set_params(0x00a0, 0x00f0, 0, 0, none, 0x07, 0);
    gap_advertisements_set_data(sizeof ADVERT, (uint8_t *)ADVERT);
    gap_advertisements_enable(1);
}

static int paired_phones(bool forget) {
    int n = 0;
    for (int i = 0; i < le_device_db_max_count(); i++) {
        int type = BD_ADDR_TYPE_UNKNOWN;
        bd_addr_t address;
        sm_key_t key;
        le_device_db_info(i, &type, address, key);
        if (type == BD_ADDR_TYPE_UNKNOWN) continue;
        n++;
        if (forget) gap_delete_bonding((bd_addr_type_t)type, address);
    }
    return n;
}

void cmd_bt(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    if (!hal_radio()) return;
    setup();
    if (!*what) {
        out("%s, %d paired phone(s)\n", !working ? "off. 'bt on' starts it" : trusted() ? "on, a phone is connected"
            : "on, waiting for a phone", paired_phones(false));
    } else if (!strcmp(what, "on")) {
        if (!working) hci_power_control(HCI_POWER_ON);
        uint64_t end = hal_now_us() + 8000000;
        while (!working && hal_now_us() < end && pause_ms(20)) {}
        if (working) say("Bluetooth is on. In a Bluetooth terminal app, connect to 'picoos'.\n"
                         "The first time, a 6-digit code appears here. Type it on the phone.\n");
        else { hci_power_control(HCI_POWER_OFF); err("Bluetooth did not start\n"); }
    } else if (!strcmp(what, "off")) {
        say("Bluetooth is off\n");
        hci_power_control(HCI_POWER_OFF);
    } else if (!strcmp(what, "forget")) {
        int n = paired_phones(true);
        say("Forgot %d phone(s). Remove 'picoos' in the phone's Bluetooth settings too.\n", n);
        if (connected()) gap_disconnect(phone);
    } else {
        err("usage: bt on|off|forget\n");
    }
}
