#!/bin/sh
# Tests Wi-Fi, the web page and Bluetooth on a Linux PC, with pretend radios.
# Needs root (virtual network card), PICO_SDK_PATH, and: pip install pyte pexpect bumble
set -e
cd "$(dirname "$0")/../.."
BT=$PICO_SDK_PATH/lib/btstack IP=$PICO_SDK_PATH/lib/lwip O=build-pc/radio
mkdir -p $O
python3 $BT/tool/compile_gatt.py src/bt.gatt $O/bt.h > /dev/null
INC="-I$O -Itests/radio -Isrc -Isrc/config -Ilittlefs -I$BT/src -I$BT/src/ble -I$BT/platform/embedded \
 -I$BT/3rd-party/micro-ecc -I$BT/3rd-party/rijndael -I$BT/3rd-party/md5 -I$IP/src/include -I$IP/contrib/ports/unix/port/include"
CHECK="-std=gnu11 -g -O1 -fsanitize=address,undefined -DWIRELESS=1 -DLWIP_DONT_PROVIDE_BYTEORDER_FUNCTIONS=1 -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR"
libs="littlefs/lfs.c littlefs/lfs_util.c $IP/src/core/*.c $IP/src/core/ipv4/*.c $IP/src/netif/ethernet.c $IP/src/apps/sntp/sntp.c
 $BT/3rd-party/micro-ecc/uECC.c $BT/3rd-party/rijndael/rijndael.c $BT/platform/embedded/btstack_tlv_flash_bank.c
 $BT/platform/embedded/hal_flash_bank_memory.c $BT/src/ble/le_device_db_tlv.c $BT/src/ble/sm.c $BT/src/ble/att_db.c
 $BT/src/ble/att_dispatch.c $BT/src/ble/att_server.c $BT/src/ad_parser.c $BT/src/hci.c $BT/src/hci_cmd.c $BT/src/hci_dump.c
 $BT/src/hci_event.c $BT/src/hci_event_builder.c $BT/src/l2cap.c $BT/src/l2cap_signaling.c $BT/src/btstack_crypto.c
 $BT/src/btstack_linked_list.c $BT/src/btstack_memory.c $BT/src/btstack_memory_pool.c $BT/src/btstack_run_loop.c
 $BT/src/btstack_run_loop_base.c $BT/src/btstack_tlv.c $BT/src/btstack_util.c"
for f in $libs; do
    o=$O/$(basename "$f" .c).o
    [ "$o" -nt "$f" ] && [ "$o" -nt src/config/lwipopts.h ] && [ "$o" -nt src/config/btstack_config.h ] || echo "$f $o"
done | xargs -r -P 4 -L 1 sh -c "gcc $CHECK $INC -w -c \$0 -o \$1"
gcc $CHECK $INC -Wall -Wextra -Wno-unused-parameter -o build-pc/picoos-radio-pc tests/host.c tests/radio/radio.c \
    src/shell.c src/clock.c src/files.c src/editor.c src/wifi.c src/web.c src/bt.c $O/*.o -lm
python3 tests/radio/test_radio.py build-pc/picoos-radio-pc "$@"
