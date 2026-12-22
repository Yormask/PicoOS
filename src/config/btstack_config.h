// Settings for BTstack, the Bluetooth library.
#pragma once
#ifndef ENABLE_BLE              // the Pico SDK sets it too
#define ENABLE_BLE
#endif
#define ENABLE_LE_PERIPHERAL
#define ENABLE_LE_SECURE_CONNECTIONS
#define ENABLE_LE_PRIVACY_ADDRESS_RESOLUTION
#define ENABLE_LE_ENHANCED_CONNECTION_COMPLETE_EVENT
#define ENABLE_LE_DATA_LENGTH_EXTENSION
#define ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS
#define ENABLE_SOFTWARE_AES128
#define ENABLE_PRINTF_HEXDUMP

#define HAVE_ASSERT
#define HAVE_EMBEDDED_TIME_MS
#define HCI_RESET_RESEND_TIMEOUT_MS     1000
#define HCI_OUTGOING_PRE_BUFFER_SIZE    4
#define HCI_ACL_PAYLOAD_SIZE            (1691 + 4)
#define HCI_ACL_CHUNK_SIZE_ALIGNMENT    4
#define MAX_ATT_DB_SIZE                 512

#define MAX_NR_HCI_CONNECTIONS          1       // one phone at a time
#define MAX_NR_L2CAP_SERVICES           2
#define MAX_NR_L2CAP_CHANNELS           2
#define MAX_NR_SM_LOOKUP_ENTRIES        3
#define MAX_NR_WHITELIST_ENTRIES        4
#define MAX_NR_LE_DEVICE_DB_ENTRIES     8
#define NVM_NUM_DEVICE_DB_ENTRIES       8
#define NVN_NUM_GATT_SERVER_CCC         4

#if PICO_ON_DEVICE
// Wi-Fi and Bluetooth share one bus to the chip, so don't let Bluetooth fill it.
// These are the values from the official pico-examples.
#define MAX_NR_CONTROLLER_ACL_BUFFERS   3
#define MAX_NR_CONTROLLER_SCO_PACKETS   3
#define ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL
#define HCI_HOST_ACL_PACKET_LEN         1024
#define HCI_HOST_ACL_PACKET_NUM         3
#define HCI_HOST_SCO_PACKET_LEN         120
#define HCI_HOST_SCO_PACKET_NUM         3
#endif
