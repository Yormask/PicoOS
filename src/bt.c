// bt: type commands from a phone or PC, with any app that has a "UART" or "terminal" screen.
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
static bool wants_key;          // the phone tries to use an earlier pairing
static bool asking;             // waiting for "bt yes": do both sides show the same number?
static bool no_screen;          // the last device had no way to show or type a number
static btstack_packet_callback_registration_t hci_events, sm_events;
static btstack_timer_source_t patience;

static char in[512], outgoing[4096];    // typed on the phone / waiting to be sent to it
static int in_len, out_len;
static uint64_t in_time;

static bool connected(void) { return phone != HCI_CON_HANDLE_INVALID; }

// Was this device paired with a person checking the number?
static bool trusted(void) {
    return connected() && gap_authenticated(phone) && gap_encryption_key_size(phone) == 16;
}

static const char *why(uint8_t status, uint8_t reason) {
    if (no_screen) return "that device can't show or type a number";
    if (status == ERROR_CODE_CONNECTION_TIMEOUT) return "it took longer than 30 seconds";
    if (status == ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION) return "the other side hung up or cancelled";
    switch (reason) {
        case SM_REASON_CONFIRM_VALUE_FAILED: return "the code was not right";
        case SM_REASON_PASSKEY_ENTRY_FAILED: return "it was cancelled";
        case SM_REASON_NUMERIC_COMPARISON_FAILED: return "one side said the numbers are different";
        case SM_REASON_AUTHENTHICATION_REQUIREMENTS:
        case SM_REASON_PAIRING_NOT_SUPPORTED: return "the other side is too old (it needs Bluetooth 4.2)";
        case SM_REASON_REPEATED_ATTEMPTS: return "too many tries, wait a minute";
        default: return "the two sides did not agree";
    }
}

// ---------------------------------------------------------------- called by the Bluetooth library

static void out_of_patience(btstack_timer_source_t *t);

static void be_patient(void) {
    btstack_run_loop_remove_timer(&patience);
    btstack_run_loop_set_timer(&patience, 120000);
    btstack_run_loop_set_timer_handler(&patience, out_of_patience);
    btstack_run_loop_add_timer(&patience);
}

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
            subscribed = greet = stop = wants_key = asking = no_screen = false;
            in_len = out_len = 0;
            be_patient();
            // No pairing request from us: we refuse the first access, and then phones start
            // pairing by themselves. iPhones don't like it the other way round.
            break;
        case ATT_EVENT_DISCONNECTED:
            if (trusted() || subscribed) notice("Bluetooth: disconnected\n");
            if (wants_key)
                notice("Bluetooth: that device remembers an old pairing. Remove 'picoos' in its\n"
                       "Bluetooth settings, then connect again.\n");
            phone = HCI_CON_HANDLE_INVALID;
            wants_key = asking = false;
            subscribed = greet = false;
            in_len = out_len = 0;
            btstack_run_loop_remove_timer(&patience);
            break;
        case HCI_EVENT_LE_META:
            if (hci_event_le_meta_get_subevent_code(packet) == HCI_SUBEVENT_LE_LONG_TERM_KEY_REQUEST) wants_key = true;
            break;
        case HCI_EVENT_ENCRYPTION_CHANGE:
        case HCI_EVENT_ENCRYPTION_CHANGE_V2:
            if (packet[2] == ERROR_CODE_SUCCESS) wants_key = false;     // it had the right one
            break;
        case ATT_EVENT_CAN_SEND_NOW:
            send_some();
            break;
        case SM_EVENT_JUST_WORKS_REQUEST:   // pairing without any check: no
            no_screen = true;
            sm_bonding_decline(sm_event_just_works_request_get_handle(packet));
            break;
        case SM_EVENT_PASSKEY_DISPLAY_NUMBER:
            be_patient();
            notice("Bluetooth: type %06lu on the other side, within 30 seconds\n",
                   (unsigned long)sm_event_passkey_display_number_get_passkey(packet));
            break;
        case SM_EVENT_NUMERIC_COMPARISON_REQUEST:
            // Always wait for a person: otherwise any device nearby could pair itself.
            be_patient();
            asking = true;
            notice("Bluetooth: does the other side show %06lu? Then accept it there, and type\n"
                   "bt yes   here, within 30 seconds\n",
                   (unsigned long)sm_event_numeric_comparison_request_get_passkey(packet));
            break;
        case SM_EVENT_PAIRING_COMPLETE:
            asking = false;
            if (sm_event_pairing_complete_get_status(packet) == ERROR_CODE_SUCCESS) {
                notice("Bluetooth: paired\n");
            } else {
                uint8_t status = sm_event_pairing_complete_get_status(packet), reason = sm_event_pairing_complete_get_reason(packet);
                notice("Bluetooth: pairing failed, %s (%u/%u)\n", why(status, reason), status, reason);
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
    sm_set_io_capabilities(IO_CAPABILITY_DISPLAY_YES_NO);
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

const char *bt_status(void) {
    return !working ? "off" : trusted() ? "on, a paired device is connected"
         : connected() ? "on, a device is connected but not paired" : "on, waiting for a phone or PC";
}

void cmd_bt(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    if (!hal_radio()) return;
    setup();
    if (!*what) {
        out("%s, %d paired device(s)\n", !working ? "off. 'bt on' starts it" : trusted() ? "on, a paired device is connected"
            : connected() ? "on, a device is connected but not paired. Until it leaves, others can't see picoos"
            : "on, waiting for a phone or PC", paired_phones(false));
    } else if (!strcmp(what, "on")) {
        if (!working) hci_power_control(HCI_POWER_ON);
        uint64_t end = hal_now_us() + 8000000;
        while (!working && hal_now_us() < end && pause_ms(20)) {}
        if (working) say("Bluetooth is on. In a Bluetooth terminal app, connect to 'picoos'.\n"
                         "The first time, both sides show a number. If they match, accept it there\n"
                         "and type 'bt yes' here.\n");
        else { hci_power_control(HCI_POWER_OFF); err("Bluetooth did not start\n"); }
    } else if (!strcmp(what, "yes") || !strcmp(what, "no")) {
        if (!at_keyboard()) { err("Only over USB\n"); return; }
        if (!asking || !connected()) { err("Nobody is trying to pair right now\n"); return; }
        asking = false;
        if (*what == 'y') sm_numeric_comparison_confirm(phone);
        else sm_bonding_decline(phone);
    } else if (!strcmp(what, "off")) {
        say("Bluetooth is off\n");
        hci_power_control(HCI_POWER_OFF);
    } else if (!strcmp(what, "forget")) {
        int n = paired_phones(true);
        say("Forgot %d device(s). Remove 'picoos' in their Bluetooth settings too.\n", n);
        if (connected()) gap_disconnect(phone);
    } else {
        err("usage: bt on|off|yes|no|forget\n");
    }
}
