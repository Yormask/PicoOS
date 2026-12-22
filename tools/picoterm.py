#!/usr/bin/env python3
"""Type commands on picoos over Bluetooth, from a Linux PC.

Pair the PC with picoos first. Then run:  python3 picoterm.py
On Arch it needs:  sudo pacman -S --needed bluez python-gobject

Ctrl+C stops the running command, Ctrl+D or 'exit' ends the connection.
"""
import re
import sys
import threading
import time

try:
    import readline  # noqa: F401  (arrow keys and history)
    from gi.repository import Gio, GLib
except ImportError:
    sys.exit("Please install python-gobject. On Arch: sudo pacman -S python-gobject")

NAME = "picoos"
TO_PICO = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
FROM_PICO = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"
PROMPT = re.compile(r"(?:^|\n)(/[^\n]*\$ )$")


class Pico:
    def __init__(self):
        self.bus = Gio.bus_get_sync(Gio.BusType.SYSTEM)
        self.text = ""              # what the Pico said and we have not shown yet
        self.news = threading.Condition()
        self.gone = False
        self.device = self.find()

    def call(self, path, interface, method, args=None, seconds=10):
        return self.bus.call_sync("org.bluez", path, interface, method, args, None,
                                  Gio.DBusCallFlags.NONE, seconds * 1000, None)

    def objects(self):
        return self.call("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects").unpack()[0]

    def find(self):
        found = [(path, parts["org.bluez.Device1"]) for path, parts in self.objects().items()
                 if parts.get("org.bluez.Device1", {}).get("Alias") == NAME]
        found = [path for path, device in found if device.get("Paired")]
        if not found:
            sys.exit("This PC is not paired with picoos. Type 'bt on' on the Pico, pair it in\n"
                     "your Bluetooth settings, then start me again.")
        return found[0]

    def property(self, name):
        return self.objects().get(self.device, {}).get("org.bluez.Device1", {}).get(name)

    def connect(self):
        self.bus.signal_subscribe("org.bluez", "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                  None, None, Gio.DBusSignalFlags.NONE, self.on_change)
        if not self.property("Connected"):
            print("Connecting...")
            self.call(self.device, "org.bluez.Device1", "Connect", seconds=30)
        end = time.time() + 20
        while not self.property("ServicesResolved"):
            if time.time() > end:
                raise TimeoutError("the Pico did not answer")
            time.sleep(0.2)
        uuids = {parts["org.bluez.GattCharacteristic1"]["UUID"]: (path, parts["org.bluez.GattCharacteristic1"])
                 for path, parts in self.objects().items()
                 if path.startswith(self.device + "/") and "org.bluez.GattCharacteristic1" in parts}
        if TO_PICO not in uuids or FROM_PICO not in uuids:
            raise RuntimeError("the terminal service is missing. Unpair picoos, then pair it again")
        self.writer, about = uuids[TO_PICO]
        self.reader = uuids[FROM_PICO][0]
        self.chunk = max(20, min(about.get("MTU", 23) - 3, 180))
        self.call(self.reader, "org.bluez.GattCharacteristic1", "StartNotify")

    def on_change(self, _bus, _sender, path, _interface, _signal, args):
        interface, changed, _ = args.unpack()
        with self.news:
            if path == getattr(self, "reader", None) and "Value" in changed:
                self.text += bytes(changed["Value"]).decode(errors="replace").replace("\r", "")
            elif path == self.device and changed.get("Connected") is False:
                self.gone = True
            self.news.notify()

    def send(self, line):
        data = line.encode() + b"\n"
        for i in range(0, len(data), self.chunk):
            args = GLib.Variant("(aya{sv})", (data[i:i + self.chunk], {"type": GLib.Variant("s", "request")}))
            try:
                self.call(self.writer, "org.bluez.GattCharacteristic1", "WriteValue", args)
            except GLib.Error:
                if self.gone or not self.property("Connected"):
                    raise ConnectionError("the Pico disconnected") from None
                raise

    def show_until_prompt(self, patience=None):
        """Prints what the Pico says. Returns its prompt, which means it is ready."""
        end = time.time() + patience if patience else None
        while True:
            with self.news:
                if not self.text and not self.gone:
                    self.news.wait(0.2)
                ready = PROMPT.search(self.text)
                if ready:                       # is that really the end?
                    size = len(self.text)
                    self.news.wait(0.1)
                    if len(self.text) != size:
                        continue
                show = self.text[:ready.start(1)] if ready else self.text
                # A prompt may arrive in pieces, so keep back a line that could become one.
                if not ready and not self.gone:
                    last = show.rfind("\n") + 1
                    if show[last:].startswith("/") and len(show) - last < 140:
                        show = show[:last]
                self.text = "" if ready else self.text[len(show):]
            print(show, end="", flush=True)
            if ready:
                return ready.group(1)
            if self.gone:
                raise ConnectionError("the Pico disconnected")
            if end and time.time() > end:
                return "/$ "

    def close(self):
        for path, interface, method in ((getattr(self, "reader", None), "org.bluez.GattCharacteristic1", "StopNotify"),
                                        (self.device, "org.bluez.Device1", "Disconnect")):
            try:
                if path and not self.gone:
                    self.call(path, interface, method)
            except GLib.Error:
                pass


def main():
    loop = GLib.MainLoop()
    threading.Thread(target=loop.run, daemon=True).start()
    pico = Pico()
    try:
        pico.connect()
        prompt = pico.show_until_prompt(patience=3)
        while True:
            try:
                line = input(prompt)
            except KeyboardInterrupt:
                print("\n(Ctrl+D ends the connection)")
                continue
            if line.strip() == "exit":
                break
            if not line.strip():
                continue
            pico.send(line)
            while True:
                try:
                    prompt = pico.show_until_prompt()
                    break
                except KeyboardInterrupt:
                    pico.send("stop")
    except EOFError:
        print()
    finally:
        pico.close()


if __name__ == "__main__":
    try:
        main()
    except GLib.Error as e:
        if "ServiceUnknown" in e.message or "not provided" in e.message or "Could not connect" in e.message:
            sys.exit("Bluetooth is not running on this PC. Try: sudo systemctl start bluetooth")
        text = e.message.split(":", 2)[-1].strip()
        sys.exit("Bluetooth problem: " + text + "\nIs the Pico nearby, and did you type 'bt on' on it?")
    except (ConnectionError, TimeoutError, RuntimeError) as e:
        sys.exit(f"\nStopped: {e}")
