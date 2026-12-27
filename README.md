# picoos

A small command line OS for the Raspberry Pi Pico 2 W: files, a text editor,
scripts, background jobs, Wi-Fi and Bluetooth, plus all the pin commands from
picoshell.

## Install

1. In picoshell type `bootsel`, or hold BOOTSEL while plugging in USB.
2. Copy `picoos.uf2` onto the RP2350 drive.
3. Wait for the LED to light up, then connect: `picocom /dev/ttyACM0`

To go back, load `picoshell.uf2` the same way. Your files stay when you load a
newer picoos.

## Try this

    help                                show every command
    status                              everything at a glance
    ls                                  list files
    cat welcome.txt                     read a file
    sh demo.sh                          run a script (flashes the LED)
    edit notes.txt                      Ctrl+S saves, Ctrl+X exits
    every 500 led toggle                blink in the background
    jobs                                see what is running
    kill 1                              stop job 1
    every 5000 temp >> temp.txt         log the temperature every 5 seconds

A button between GP15 and GND that controls the LED:

    pull 15 up
    every 50 "if 15 0 led on; if 15 1 led off"

## Wi-Fi

    wifi scan                           see the networks around you
    wifi join My Network                asks for the password, shows stars
    wifi                                status and address
    web on                              web page that controls the LED

Open the address on a phone or PC on the same Wi-Fi. The Pico joins the network
by itself from then on. To start the web page at power-on too, add `web on` to
`/boot.sh`.

- Only 2.4 GHz networks work, the chip has no 5 GHz.
- The password is saved on the Pico in `/wifi.cfg`, readable by anyone who can
  use its command line. `wifi forget` deletes it.
- Everyone on your Wi-Fi can open the web page. It can only switch the LED.

## Clock

With Wi-Fi connected, the Pico gets the time from the internet (pool.ntp.org), right
after connecting and then every hour.

    date zone London                    choose your city, once
    date                                date and time
    at 18:00 led on                     run something once at that time
    daily 23:00 led off                 run something every day
    every 60000 stamp temp >> temp.txt  log the temperature with the time in front

- Summer time is automatic. If a country changes its rules, picoos needs an update.
- Jobs are gone after a restart. Put the ones you want to keep in `/boot.sh`.
- The Pico has no battery for its clock, so without Wi-Fi it doesn't know the time
  after a start. `date set 2026-12-31 18:00` sets it by hand.

## Bluetooth

    bt on

Then open a Bluetooth terminal app and connect to `picoos`: for example "Serial
Bluetooth Terminal" on Android (under Bluetooth LE), or "Bluefruit Connect" on an
iPhone (UART). The first time, the phone and the USB terminal show the same 6-digit
number. Accept it on the phone and type `bt yes` on the USB terminal, within 30
seconds.

From a Linux PC, pair in your Bluetooth settings the same way, then run:

    sudo pacman -S --needed bluez python-gobject
    python3 tools/picoterm.py

- The phone's own Bluetooth settings may not list `picoos`. Use the app.
- Only one device can be connected at a time, and others can't see `picoos` until
  it leaves. `bt` shows if something is connected.
- If pairing fails, the USB terminal says why.
- Now you can type commands on the phone. `stop` stops a running one.
- A paired device can do almost everything the command line can. `bt forget`
  removes all of them. Never type `bt yes` for a number you don't recognise.
- `bt on` in `/boot.sh` starts it at power-on. Pair the phone once over USB first.

## Run something at power-on

Put commands in `/boot.sh`, for example with `edit /boot.sh`. They run without a
computer attached. If a boot script misbehaves, connect, press Ctrl+C, then
`kill all` and `rm /boot.sh`.

## Good to know

- The disk is 1 MB. Files survive unplugging, also in the middle of a save:
  you get the old or the new version, not a broken one.
- `edit` opens files up to 32 KB, scripts can be up to 16 KB.
- Flash wears out after very many writes, so log every few seconds, not every
  few milliseconds.
- One program runs at a time. Jobs take turns while the shell is waiting, so a
  job that takes long makes typing feel slow. Ctrl+C stops it.
- There is no `*.txt` matching.
- Never put more than 3.3 V on a pin.

## What is in here

- `picoos.uf2`: ready to load on a Pico 2 W
- `src/`: the source code
- `littlefs/`: the file system, by the littlefs authors (see `littlefs/LICENSE.md`)
- `tools/picoterm.py`: Bluetooth terminal for a Linux PC
- `tools/make_zones.py`: updates the time zones
- `tests/`: automatic tests
- `first-programs/`: the earlier ones, `led_on`, `blink` and `picoshell`

## Build it yourself (Arch)

    sudo pacman -S cmake python base-devel arm-none-eabi-gcc arm-none-eabi-newlib
    git clone -b 2.3.1 --recurse-submodules --shallow-submodules https://github.com/raspberrypi/pico-sdk ../pico-sdk
    PICO_SDK_PATH=$PWD/../pico-sdk cmake -B build
    cmake --build build -j

The result is `build/picoos.uf2`.

## Test it

The shell, files and editor on a PC, including power cuts while saving:

    pip install pyte pexpect tzdata
    tests/run.sh

Wi-Fi, the web page and Bluetooth, with pretend radios and a simulated phone:

    pip install pyte pexpect bumble
    sudo PICO_SDK_PATH=$PWD/../pico-sdk tests/radio/run.sh

The real firmware on an emulated Pico (without the radios):

    PICO_SDK_PATH=$PWD/../pico-sdk cmake -B build-pico -DPICO_BOARD=pico
    cmake --build build-pico -j
    cd tests/emulator
    npm install
    curl -L https://raw.githubusercontent.com/wokwi/rp2040js/main/demo/bootrom.ts | sed 's/: Uint32Array//' > bootrom.js
    node run.js ../../build-pico

## Libraries in picoos.uf2

littlefs (files), lwIP (network), BTstack (Bluetooth), the CYW43 driver and the
Pico SDK. BTstack and the CYW43 driver have their own licences, which allow use on
Raspberry Pi chips: see `LICENSE.RP` in the Pico SDK's `pico_btstack` folder and in
the driver.
