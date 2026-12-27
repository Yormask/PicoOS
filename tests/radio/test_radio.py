"""Tests Wi-Fi, the web page and Bluetooth. Start it with run.sh."""
import asyncio, http.client, json, os, re, signal, socket, sys, tempfile, time
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from term import Term, check, fails
from bumble.controller import Controller
from bumble.device import Device, Peer
from bumble.core import ProtocolError, UUID
from bumble.hci import Address
from bumble.host import Host
from bumble.link import LocalLink
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.transport import open_transport

import bumble.gatt_client
bumble.gatt_client.GATT_REQUEST_TIMEOUT = 5
if os.getenv("DEBUG"): import logging; logging.basicConfig(level=logging.DEBUG, filename=os.getenv("DEBUG"))

EXE = os.path.abspath(sys.argv[1])
TMP = tempfile.mkdtemp()
IP = "192.168.77.2"

def ask(method, path, headers={}, raw=None):
    if raw is not None:
        s = socket.create_connection((IP, 80), 5); s.sendall(raw); data = b""
        s.settimeout(8)
        try:
            while d := s.recv(4096): data += d
        except ConnectionResetError: data += b"RESET"
        return data
    c = http.client.HTTPConnection(IP, 80, timeout=5); c.request(method, path, headers=headers)
    r = c.getresponse(); return r.status, r.read().decode()

class Internet:
    """A name server that knows only pool.ntp.org, and a time server."""
    def __init__(self): self.now = 1830297599.5; self.asked = []; self.reply = True; self.socks = {}
    def start(self):
        import threading
        for port, answer in ((53, self.dns), (123, self.ntp)):
            s = self.socks[port] = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(("0.0.0.0", port))
            threading.Thread(target=self.serve, args=(s, answer), daemon=True).start()
    def serve(self, s, answer):
        while True:
            q, who = s.recvfrom(2000); a = answer(q)
            if a and self.reply: s.sendto(a, who)
    def dns(self, q):
        end = q.index(b"\0", 12) + 5; self.asked.append(q[12:end - 5])
        return q[:2] + bytes([0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0]) + q[12:end] + bytes([0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 77, 1])
    def ntp(self, q):
        import struct
        t = self.now + 2208988800; stamp = struct.pack("!II", int(t), int(t % 1 * 2**32))
        return bytes([0x24, 2, 6, 0xec]) + bytes(8) + b"TEST" + stamp + q[40:48] + stamp + stamp

async def served(t, f, *a, **k):
    """Runs a blocking network call while the terminal keeps being read."""
    job = asyncio.create_task(asyncio.to_thread(f, *a, **k))
    while not job.done(): await asyncio.to_thread(t.pump, .02)
    return job.result()

async def wifi(port):
    disk = TMP + "/w"; net = Internet(); net.start()
    t = await asyncio.to_thread(Term, EXE, disk, env={"PICOOS_HCI": port})
    run = lambda *a: asyncio.to_thread(t.run, *a)
    keys = lambda *a: asyncio.to_thread(t.keys, *a)
    check("wifi off", await run("wifi"), lambda s: s.startswith("off."))
    s = await run("wifi scan", .7)
    check("scan order", [l.split("  ")[0] for l in s.split("\n")[1:]], ["Home", "New House", "Cafe", "Far away", "?[2JEvil"])
    check("scan locks", s, lambda s: re.search(r"Home +strong +password", s) and re.search(r"Cafe +weak +open", s))
    await keys("wifi join Home\r", .3); await keys("wrongpassXY\x7f\x7f\r", 5)
    check("password hidden", t.text(), lambda s: "wrong" not in s and "****" in s)
    check("wrong password", t.text(), lambda s: "Is the password right?" in s)
    check("nothing saved", await run("ls"), lambda s: "wifi.cfg" not in s)
    await keys("wifi join Home\r", .3); await keys("short\r", .3); check("short password", t.text(), lambda s: "at least 8" in s)
    await keys("wifi join Nowhere\r", .3); await keys("whatever1\r", 5); check("no such network", t.text(), lambda s: "Check the name" in s)
    await keys("wifi join New House\r", .3); await keys("secret456\r", 2.2)
    check("WPA3, name with space", t.text(), lambda s: "connected to New House, address 192.168.77.2" in s)
    await keys("wifi join Home\r", .3); await keys("secret123\r", .8)
    check("joined", await run("wifi"), "connected to Home\naddress 192.168.77.2\nsignal  strong (-48 dBm)")
    check("internet time", await run("date"), lambda s: "Friday 2027-12-31 23:59:59  UTC" in s or "Saturday 2028-01-01 00:00:0" in s); check("asked for", net.asked[:1], [b"\x04pool\x03ntp\x03org"])
    check("my time", await run("date zone tokyo"), lambda s: "Saturday 2028-01-01 0" in s and "Asia/Tokyo" in s)
    check("status", await run("status"), lambda s: "Wi-Fi      connected to Home, 192.168.77.2, signal strong" in s and "web page   off" in s and "Bluetooth  off" in s)
    check("not in history", await run("cat wifi.cfg"), "Home\nsecret123")
    await keys("\033[A" * 6); check("history", t.text(), lambda s: s.rstrip().endswith("wifi join Home")); await keys("\x15")
    net.now += 86400 * 31; os.kill(t.p.pid, signal.SIGUSR1); await keys("echo typ", .4)
    check("connection lost", t.text(), lambda s: "lost Home" in s and s.rstrip().endswith("$ echo typ")); await keys("ed\r", 2.8)
    check("reconnected", await run("wifi"), lambda s: s.startswith("connected to Home"))

    check("asked again after reconnecting", await run("date"), lambda s: "2028-02-01 0" in s)
    check("web on", await run("web on"), lambda s: "http://192.168.77.2" in s)
    st, page = await served(t, ask, "GET", "/"); check("page", (st, "Pico LED" in page, page.endswith("</html>")), (200, True, True))
    st, s = await served(t, ask, "GET", "/state"); check("state", (st, json.loads(s)["led"], json.loads(s)["temp"]), (200, True, 23.5) if json.loads(s)["temp"] == 23.5 else (200, True, 23.4))
    H = {"X-PicoOS": "1"}
    st, s = await served(t, ask, "POST", "/led/off", H); check("led off", (st, json.loads(s)["led"]), (200, False)); check("led really off", await run("led"), "[led is off]")
    st, s = await served(t, ask, "POST", "/led/blink", H); check("blink", json.loads(s)["blink"], 250)
    st, s = await served(t, ask, "POST", "/led/on", {"x-picoos": "1"}); check("led on", json.loads(s)["led"], True)
    for name, args, want in [("other site", ("POST", "/led/off"), 403), ("GET can't switch", ("GET", "/led/off"), 405), ("404", ("GET", "/wifi.cfg"), 404),
                             ("long path", ("GET", "/" + "a" * 900), 404), ("bad led", ("POST", "/led/fire", H), 404), ("DELETE", ("DELETE", "/"), 405)]:
        check(name, (await served(t, ask, *args))[0], want)
    check("led unchanged", await run("led"), "[led is on]")
    check("huge request", await served(t, ask, "", "", raw=b"GET / HTTP/1.1\r\nX: " + b"a" * 1400 + b"b" * 1400), lambda b: b"431" in b or b"RESET" in b)
    check("binary junk", await served(t, ask, "", "", raw=bytes(range(256)) + b"\r\n\r\n"), lambda b: b"405" in b or b == b"RESET")
    check("slow request", await served(t, ask, "", "", raw=b"GET /sta"), lambda b: b in (b"", b"RESET"))
    many = await served(t, lambda: [ask("GET", "/")[0] for _ in range(40)]); check("40 in a row", many, [200] * 40)
    idle = [socket.create_connection((IP, 80), 5) for _ in range(1)]
    def crowd():
        import concurrent.futures as f
        def one(_):
            for _ in range(20):
                try: return ask("GET", "/")[0]
                except OSError: time.sleep(.05)
        with f.ThreadPoolExecutor(10) as x: return list(x.map(one, range(30)))
    check("30 at once", await served(t, crowd), [200] * 30)
    [s.close() for s in idle]
    await keys("sleep 3000\r", .05); check("web during a command", (await served(t, ask, "GET", "/state"))[0], 200); await keys("\x03")
    check("web off", await run("web off"), "The web page is off")
    try: await served(t, ask, "GET", "/"); check("refused", True, False)
    except OSError: pass
    check("web on again", await run("web on"), lambda s: "http://" in s); check("page again", (await served(t, ask, "GET", "/"))[0], 200)
    await run("echo web on > boot.sh"); check("exit", await asyncio.to_thread(t.close), 0)
    t = await asyncio.to_thread(Term, EXE, disk, env={"PICOOS_HCI": port}); await asyncio.to_thread(t.pump, .6)
    check("joins by itself", t.text(), lambda s: "connected to Home" in s); check("web from boot.sh", (await served(t, ask, "GET", "/"))[0], 200)
    check("job", await run("every 100000 wifi off; sleep 50"), lambda s: "wifi: not allowed in a background job" in s); await run("kill all")
    await run("wifi forget"); check("forgotten", await run("ls"), lambda s: "wifi.cfg" not in s); check("exit 2", await asyncio.to_thread(t.close), 0)

class Phone:
    """A phone with a Bluetooth terminal app."""
    def __init__(self, link, name, code, address):
        controller = Controller(name, link=link)
        host = Host(); host.controller = controller; self.code = code; self.text = ""
        self.device = Device(name=name, address=Address(address), host=host)
        phone = self
        class Delegate(PairingDelegate):
            async def get_number(self): return await phone.code()
            async def confirm(self, auto=False): return True
            async def compare_numbers(self, number, digits): phone.number = number; return await phone.compare()
        async def yes(): return True
        self.io = PairingDelegate.DISPLAY_OUTPUT_AND_KEYBOARD_INPUT; self.number = None; self.compare = yes
        self.device.pairing_config_factory = lambda c: PairingConfig(sc=self.sc, mitm=self.mitm, bonding=True, delegate=Delegate(self.io))
        self.sc = self.mitm = True; self.connection = None
    async def connect(self):
        found = asyncio.get_running_loop().create_future()
        self.device.on("advertisement", lambda a: "picoos" in str(a.data) and not found.done() and found.set_result(a.address))
        await self.device.power_on(); await self.device.start_scanning(); address = await asyncio.wait_for(found, 5); await self.device.stop_scanning()
        self.connection = await self.device.connect(address); self.peer = Peer(self.connection); await self.peer.request_mtu(185); await self.peer.discover_services()
        await self.peer.discover_characteristics()
        self.rx, = self.peer.get_characteristics_by_uuid(UUID("6E400002-B5A3-F393-E0A9-E50E24DCCA9E"))
        self.tx, = self.peer.get_characteristics_by_uuid(UUID("6E400003-B5A3-F393-E0A9-E50E24DCCA9E"))
    async def listen(self):
        def got(v): self.text += bytes(v).decode(errors="replace")
        await self.tx.discover_descriptors(); await self.tx.subscribe(got); await asyncio.sleep(.4)
    async def say(self, text, wait=.6):
        self.text = ""
        for i in range(0, len(text), 100): await self.rx.write_value(text[i:i + 100].encode(), with_response=True)
        end = time.time() + 8; await asyncio.sleep(wait)
        while not self.text.endswith("$ ") and time.time() < end: await asyncio.sleep(.05)
        return self.text
    async def bye(self):
        try: await asyncio.wait_for(self.connection.disconnect(), 2)
        except Exception: pass      # the Pico may have hung up already
        await asyncio.sleep(.3)

async def bluetooth(port, link):
    disk = TMP + "/b"
    t = await asyncio.to_thread(Term, EXE, disk, env={"PICOOS_HCI": port}); alive = True
    async def reader():
        while alive: await asyncio.to_thread(t.pump, .03); await asyncio.sleep(.01)
    async def usb(s, wait=.5): t.p.send(s); await asyncio.sleep(wait)
    def codes(): return [int(x) for x in re.findall(r"type (\d{6}) on the other side", t.raw.decode())]
    def numbers(): return [int(x) for x in re.findall(r"show (\d{6})\?", t.raw.decode())]
    async def new(what):
        n = len(what())
        for _ in range(200):
            if len(what()) > n: return what()[-1]
            await asyncio.sleep(.03)
    async def right(): return codes()[-1] if codes() else await new(codes)
    async def wrong(): return (await right() + 1) % 1000000
    async def pair(p, reply="yes", wait=0):
        """Pairs by comparing numbers. Returns None if it worked."""
        shown = asyncio.create_task(new(numbers)); job = asyncio.create_task(p.connection.pair())
        n = await shown
        if n is None: job.cancel(); return "no number"
        check("same number on both sides", p.number, n); await asyncio.sleep(wait)
        if reply: await usb(f"bt {reply}\r", .3)
        try: await asyncio.wait_for(job, 8 if reply else 3); return None
        except Exception as e: return repr(e)
    async def refused(p, name):
        try: await asyncio.wait_for(p.connection.pair(), 6); check(name, "paired", "refused")
        except Exception: await asyncio.sleep(.3)
    reading = asyncio.create_task(reader())
    await usb("bt\r"); check("bt off", t.text(), lambda s: "off. 'bt on' starts it, 0 paired" in s)
    await usb("bt on\r", 2.5); check("bt on", t.text(), lambda s: "Bluetooth is on" in s)
    await usb("bt yes\r"); check("nothing to confirm", t.text(), lambda s: "Nobody is trying to pair" in s)

    # A stranger, who does not pair
    a = Phone(link, "stranger", right, "F0:F1:F2:F3:F4:01"); await a.connect()
    for what in (lambda: a.rx.write_value(b"echo hacked > h.txt\n", with_response=True), lambda: a.tx.subscribe(lambda v: None)):
        try: await asyncio.wait_for(what(), 5); check("stranger refused", "allowed", "refused")
        except Exception as e: check("stranger refused", str(e), lambda s: "AUTHENT" in s.upper() or "ENCRYPT" in s.upper())
    await a.rx.write_value(b"echo hacked > h.txt\n", with_response=False); await asyncio.sleep(.6)
    await usb("ls\r"); check("stranger did nothing", t.text(), lambda s: "h.txt" not in s)
    await usb("bt\r"); check("stranger shown", t.text(), lambda s: "connected but not paired" in s)

    # The stranger accepts the number, but nobody types 'bt yes', or the answer is no
    check("not without us", await pair(a, None), lambda r: r is not None); await a.bye(); await a.connect()
    check("we say no", await pair(a, "no"), lambda r: r is not None); check("no explained", t.text(), lambda s: "numbers are different (5/12)" in s); await a.bye()
    async def no(): return False
    a.compare = no; await a.connect(); check("they say no", await pair(a), lambda r: r is not None); await a.bye()

    # A device without screen and keys, and a wrong code on one with only keys
    b = Phone(link, "no screen", right, "F0:F1:F2:F3:F4:02"); b.io = PairingDelegate.NO_OUTPUT_NO_INPUT; b.mitm = False; await b.connect(); await refused(b, "no screen"); await b.bye()
    check("no screen explained", t.text(), lambda s: "can't show or type a number (5/8)" in s)
    c = Phone(link, "keys only", wrong, "F0:F1:F2:F3:F4:03"); c.io = PairingDelegate.KEYBOARD_INPUT_ONLY; await c.connect(); await refused(c, "wrong code"); await c.bye()
    check("wrong code explained", t.text(), lambda s: "the code was not right (5/4)" in s)
    await usb("bt\r"); check("still nobody", t.text(), lambda s: "0 paired device(s)\n" in s.split("$ bt\n")[-1])

    # A PC, which can only compare numbers. This is what failed in 1.1.1
    p = Phone(link, "pc", right, "F0:F1:F2:F3:F4:06"); p.io = PairingDelegate.DISPLAY_OUTPUT_AND_YES_NO_INPUT; await p.connect()
    check("pc pairs", await pair(p), None); await p.listen(); check("pc command", await p.say("echo pc\n"), "pc\r\n/$ "); check("no 'bt yes' from there", await p.say("bt yes\n"), lambda s: "Only over USB" in s); await p.bye(); await usb("bt forget\r")

    # The owner, who takes a while
    d = Phone(link, "owner", right, "F0:F1:F2:F3:F4:04"); await d.connect()
    check("owner pairs", await pair(d, wait=6), None); await d.listen(); await usb("echo halfway\r")
    check("paired", t.text(), lambda s: "Bluetooth: paired" in s and "echo halfway\nhalfway" in s)
    check("greeting", d.text, lambda s: s.startswith("picoos. Type help") and s.endswith("/$ "))
    check("echo", await d.say("echo hello\n"), "hello\r\n/$ "); check("no newline", await d.say("calc 6*7"), "42\r\n/$ "); check("crlf", await d.say("pwd\r\n"), "/\r\n/$ ")
    check("status over Bluetooth", await d.say("status\n"), lambda s: "Bluetooth  on, a paired device is connected" in s)
    check("two commands", await d.say("echo a\necho b\n"), "a\r\n/$ b\r\n/$ "); check("help is complete", await d.say("help\n", 1), lambda s: "WIRELESS" in s and "clear the screen" in s and "SHELL" in s and s.count("\n") > 30)
    await d.say("mkdir n; cd n; echo from phone > p.txt\n"); await usb("cat /n/p.txt\r"); check("file from phone", t.text(), lambda s: "\nfrom phone\n" in s); await d.say("cd /\n")
    for cmd in ("edit x", "format yes"): check(cmd, await d.say(cmd + "\n"), lambda s: "not allowed from the phone" in s)
    check("join needs USB", await d.say("wifi join Home\n"), lambda s: "over USB" in s); check("line too long", await d.say("echo " + "x" * 300 + "\n"), lambda s: "too long" in s or "xxx" in s)
    await d.rx.write_value(b"repeat 0 sleep 10\n", with_response=True); await asyncio.sleep(.5); check("stop", await d.say("stop\n", .5), "stopped\r\n/$ ")
    await usb("sleep 1500 > s.txt\r", .2); check("during a USB command", await d.say("echo hi\n"), "hi\r\n/$ "); await usb("", 1.2); await usb("ls s.txt\r"); check("redirect kept apart", t.text(), lambda s: "      0  s.txt" in s)
    check("job from phone", await d.say("every 200 echo x >> j.txt\n"), lambda s: "job 1 started" in s); await asyncio.sleep(.7); check("job ran", await d.say("kill all; cat j.txt\n"), lambda s: s.count("x\r\n") >= 3)
    await d.rx.write_value(b"repeat 0 sleep 10\n", with_response=True); await asyncio.sleep(.3); await d.bye(); await usb("echo free\r"); check("phone gone, command stopped", t.text(), lambda s: "\nfree\n" in s and "disconnected" in s)
    await usb("bt\r"); check("one phone", t.text(), lambda s: "waiting for a phone or PC, 1 paired" in s)

    # Comes back without a code, also after a restart
    asked = len(numbers()); await d.connect(); await d.connection.encrypt(); await d.listen(); check("known phone", await d.say("echo again\n"), "again\r\n/$ ")
    check("not asked again", len(numbers()), asked); await usb("bt off\r", .5); await usb("bt\r"); check("bt off", t.text(), lambda s: "off. 'bt on' starts it, 1 paired" in s)
    await asyncio.sleep(.3); alive = False; await reading; check("exit", await asyncio.to_thread(t.close), 0)
    t = await asyncio.to_thread(Term, EXE, disk, env={"PICOOS_HCI": port}); alive = True; reading = asyncio.create_task(reader())
    await usb("bt on\r", 2.5); await d.connect(); await d.connection.encrypt(); await d.listen(); check("after restart", await d.say("echo still me\n"), "still me\r\n/$ ")
    await usb("bt forget\r", .6); check("forget", t.text(), lambda s: "Forgot 1 device" in s); await usb("bt\r"); check("none left", t.text(), lambda s: "0 paired" in s)

    # The phone still remembers, the Pico does not
    await d.bye(); await d.connect()
    try: await asyncio.wait_for(d.connection.encrypt(), 5); check("old key", "accepted", "refused")
    except Exception: pass
    await d.bye(); await asyncio.sleep(.4); check("old pairing explained", t.text(), lambda s: "remembers an old pairing" in s)

    # The other way round: the phone has forgotten the Pico
    e = Phone(link, "again", right, "F0:F1:F2:F3:F4:05"); await e.connect(); check("pairs", await pair(e), None); await e.bye()
    f = Phone(link, "again, erased", right, "F0:F1:F2:F3:F4:05"); await f.connect(); check("pairs again", await pair(f), None); await f.listen()
    check("works again", await f.say("echo new\n"), "new\r\n/$ "); await usb("bt\r"); check("still one device", t.text(), lambda s: "a paired device is connected, 1 paired" in s)
    alive = False; await reading; check("exit 2", await asyncio.to_thread(t.close), 0)

async def main():
    link = LocalLink(); port = "9544"
    server = await open_transport("tcp-server:127.0.0.1:" + port)
    chip = Controller("pico", host_source=server.source, host_sink=server.sink, link=link, public_address="C0:00:00:00:00:01")
    for f in ((wifi, port), (bluetooth, port, link)):
        if len(sys.argv) > 2 and sys.argv[2] != f[0].__name__: continue
        try: await asyncio.wait_for(f[0](*f[1:]), 100)
        except Exception as e:
            import traceback; fails.append(f[0].__name__); traceback.print_exc()
    print("FAILED: " + ", ".join(fails) if fails else "all radio tests passed"); sys.stdout.flush(); os._exit(bool(fails))
asyncio.run(main())
