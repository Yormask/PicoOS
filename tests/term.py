"""A terminal connected to the PC build of picoos, shared by the tests."""
import os, time
import pexpect, pyte

fails = []

class Term:
    def __init__(self, exe, disk, rows=24, cols=80, env=None):
        self.screen = pyte.HistoryScreen(cols, rows, history=5000)
        self.stream = pyte.ByteStream(self.screen)
        e = dict(os.environ, PICOOS_DISK=disk, **(env or {}))
        self.p = pexpect.spawn(exe, env=e, dimensions=(rows, cols), timeout=5)
        self.p.delaybeforesend = None
        self.rows, self.cols, self.raw = rows, cols, b""
        self.pump(0.4)
    def pump(self, t=0.12):
        end = time.time() + t; last = end + 1.5
        while time.time() < min(end, last):
            try: d = self.p.read_nonblocking(65536, 0.02)
            except pexpect.TIMEOUT: continue
            except pexpect.EOF: break
            self.raw += d
            self.stream.feed(d)
            if b"\033[6n" in d: self.p.send(f"\033[{self.rows};{self.cols}R")
            end = max(end, time.time() + 0.06)
    def keys(self, s, t=0.12): self.p.send(s); self.pump(t)
    def run(self, cmd, t=0.12):
        self.raw = b""; self.keys(cmd + "\r", t)
        s = pyte.Screen(200, 400); s.set_mode(pyte.modes.LNM)
        pyte.ByteStream(s).feed(self.raw)
        lines = [l.rstrip() for l in s.display]
        while lines and not lines[-1]: lines.pop()
        return "\n".join(lines[1:-1])
    def text(self): return "\n".join(l.rstrip() for l in self.screen.display)
    def close(self): self.p.send("\x04"); self.p.expect(pexpect.EOF); self.p.close(); return self.p.exitstatus

def check(name, got, want):
    ok = want(got) if callable(want) else got == want
    if os.getenv('VERBOSE'): print('ok  ' if ok else 'FAIL', name, flush=True)
    if not ok: fails.append(name); print(f"FAIL {name}\n   got: {str(got)[-400:]!r}\n  want: {want!r}")
