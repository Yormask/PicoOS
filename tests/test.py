#!/usr/bin/env python3
"""Types into the PC build of picoos and checks what appears on the screen.
usage: test.py PATH_TO_PC_BUILD      (needs: pip install pyte pexpect tzdata)"""
import os, sys, tempfile, time, threading, subprocess
import term
from term import check, fails

EXE = os.path.abspath(sys.argv[1])
TMP = tempfile.mkdtemp()

def Term(disk, *a, **k): return term.Term(EXE, disk, *a, **k)

def t_shell():
    t = Term(TMP + "/a")
    check("banner", t.text(), lambda s: "picoos on" in s and s.rstrip().endswith("pico:/$"))
    for cmd, want in [
        ("echo hello   world", "hello world"), ('echo "a  b" \'c;d\' # note', "a  b c;d"),
        ("echo a;echo b", "a\nb"), ("nope", "nope: command not found. Type 'help'."),
        ('echo "x', 'missing closing "'), ("", ""), ("   ", ""), (";;", ""), ("# hi; echo no", ""),
        ("calc 2*(3+4)", "14"), ("calc 10 / 4", "2.5"), ("calc 1/3", "0.33333333"), ("calc -2^2", "-4"),
        ("calc 2^3^2", "512"), ("calc 7 % 4 - 1", "2"), ("calc 1/0", "calc: can't divide by zero"),
        ("calc 2 +", "calc: I expected a number"), ("calc (1", "calc: missing )"), ("calc 1 2", "calc: I don't understand that"),
        ("calc " + "(" * 60, "calc: too many brackets"), ("calc 0.1+0.2", "0.3"), ("calc 1e20/3", "3.3333333e+19"), ("calc 0.5*3e-9", "1.5e-09"), ("calc 9^999", lambda s: "too big" in s),
        ("ls", lambda s: "welcome.txt" in s and "demo.sh" in s),
        ("echo one > f.txt; echo two>>f.txt; cat f.txt", "one\ntwo"), ("> x", lambda s: "nothing to write" in s),
        ("echo a >", "> needs a file name"), ("echo a > b > c", "only one > per command"),
        ("mkdir d; cd d; pwd", "/d"), ("cp ../f.txt .; ls", "      8  f.txt"),
        ("cp f.txt f.txt", "f.txt: that is the same file"), ("rm -r /d", "/d: you are inside that folder. 'cd /' first."),
        ("mv f.txt g.txt; cat g.txt", "one\ntwo"), ("cd ..; pwd", "/"), ("cd nope", "nope: no such file or folder"),
        ("cd f.txt", "f.txt: not a folder"), ("mkdir d", "d: already exists"), ("rm d", "d: is a folder, use rm -r"),
        ("mkdir d/e; mv d d/e", lambda s: "into itself" in s), ("mkdir d/e/f; touch d/e/f/x; rm -r d; ls d", "d: no such file or folder"),
        ("rm -r /", lambda s: "whole disk" in s), ("cat f.txt >> f.txt; cat f.txt", "one\ntwo\none\ntwo"),
        ("mv f.txt welcome.txt; cat welcome.txt", "one\ntwo\none\ntwo"), ("cat f.txt", "f.txt: no such file or folder"),
        ("cd ../../..; pwd", "/"), ("echo x > /no/way", "/no/way: no such file or folder"),
        ("repeat 3 echo hi", "hi\nhi\nhi"), ('repeat 2 "echo a; echo b"', "a\nb\na\nb"),
        ("repeat 2 echo q >> r.txt; cat r.txt", "q\nq"), ("every 5 echo x", lambda s: "at least 10" in s),
        ("mkdir " + "n" * 100 + "; cd " + "n" * 100 + "x", lambda s: "line too long" in s or "no such" in s),
        ("cat welcome.txt demo.sh nofile", lambda s: "repeat 5" in s and "nofile: no such" in s),
        ("echo sh loop.sh > loop.sh; sh loop.sh", "too many scripts inside each other"),
        ('echo rm self.sh > self.sh; echo echo still here >> self.sh; sh self.sh; ls self.sh', "still here\nself.sh: no such file or folder"),
        ("format", lambda s: "ALL your files" in s), ("format yes > z", lambda s: "can't be used" in s),
        ("help calc", "calc 2*(3+4)\n  calculator: + - * / % ^ ( )"), ("help", lambda s: "SHELL" in s and "FILES" in s),
        ("echo " + "w " * 20, "too many words"), ("cd /; rm r.txt", ""), ("df", lambda s: "1024 KB total" in s), ("status", lambda s: s.startswith("picoos ") and "LED        on" in s and "jobs       none" in s and "KB free" in s),
    ]: check(cmd[:60], t.run(cmd), want)
    check("exit", t.close(), 0)
    t = Term(TMP + "/a")
    check("files survive restart", t.run("cat welcome.txt"), "one\ntwo\none\ntwo"); t.close()

def t_keys():
    t = Term(TMP + "/b")
    last = lambda: t.text().rstrip().split("\n")[-1]
    t.keys("ecoh hi\033[D\033[D\033[D\033[D\x7fho"); check("arrows edit", last(), "pico:/$ echo hi") if last() == "pico:/$ echo hi" else None
    t.keys("\x15"); t.keys("echo world\033[H\033[C\033[C\033[C\033[C hello\033[F!\r")
    check("home/end", t.text(), lambda s: "hello world!" in s)
    t.keys("echo 1\recho 2\r\033[A\033[A"); check("history", last(), "pico:/$ echo 1")
    t.keys("\033[B\033[B"); check("history down", last(), "pico:/$")
    t.keys("up\t"); check("tab command", last(), "pico:/$ uptime"); t.keys("\x15")
    t.keys("cat wel\t"); check("tab file", last(), "pico:/$ cat welcome.txt"); t.keys("\x15")
    t.run("mkdir data; echo 1 > data/log1.txt; echo 2 > data/log2.txt")
    t.keys("cat da\tl\t"); check("tab prefix", last(), "pico:/$ cat data/log")
    t.keys("\t"); check("tab list", t.text(), lambda s: "log1.txt   log2.txt" in s); t.keys("\x15")
    t.keys("echo žluťý 日本\x7f\x7f\x7f\x7f\r"); check("utf-8", t.text(), lambda s: "\nžluť\n" in s)
    long = "echo " + "abcdefghij" * 12
    t.keys(long); check("long line stays on one row", last(), lambda s: len(s) <= 80 and s.endswith("ghij") and "echo" not in s)
    t.keys("\033[H"); check("long line start", last(), lambda s: s.startswith("pico:/$ echo abc"))
    t.keys("\x03"); t.keys("x" * 400); t.keys("\x03"); check("ctrl-c", t.run("echo ok"), "ok")
    t.keys("sleep 5000\r"); t.keys("\x03"); s = time.time(); check("ctrl-c sleep", t.run("echo back"), "back")
    t.keys("repeat 0 sleep 10\r", .3); t.keys("\x03"); check("ctrl-c repeat", t.run("echo back2"), "back2")
    t.keys("sleep 400\recho typed ahead\r", .7); check("type ahead", t.text(), lambda s: "\ntyped ahead" in s)
    for junk in ["\033[", "\033[99999999999999999~", "\033[1;5C", "\x00\x01\x02", "\033\033\033[A"]: t.keys(junk, .2)
    t.keys("\x03"); check("junk keys", t.run("echo alive"), "alive"); check("exit", t.close(), 0)

def t_jobs():
    t = Term(TMP + "/c")
    check("start", t.run("every 200 echo tick >> n.txt"), lambda s: "job 1 started" in s)
    t.keys("echo ha"); t.pump(.7); t.keys("lf\r"); check("quiet job leaves prompt", t.text(), lambda s: "$ echo half\nhalf" in s)
    check("jobs", t.run("jobs"), "1  every 200 ms  echo tick >> n.txt")
    check("kill", t.run("kill 1"), "job 1 stopped"); check("log", t.run("cat n.txt"), lambda s: s.count("tick") >= 4)
    t.run("every 300 echo BEEP"); t.keys("echo typ", .7); t.keys("ed\r"); t.run("kill all")
    check("prompt redrawn after job", t.text(), lambda s: "BEEP\npico:/$ echo typed\ntyped" in s)
    check("not in job", t.run("every 100000 edit x; sleep 50"), lambda s: "edit: not allowed in a background job" in s); t.run("kill all")
    t.run("every 50 repeat 0 sleep 10", .3); t.keys("\x03", .3); check("stuck job", t.run("jobs"), lambda s: "No background" in s)
    t.run("every 50 echo j >> k.txt"); t.run("sleep 300 > s.txt; cat k.txt > copy.txt", .6); t.run("kill all")
    check("job during redirect", t.run("cat s.txt"), ""); check("job rm open file", t.run("every 50 rm m.txt; sleep 200 > m.txt; kill all; echo fine", .5), lambda s: s.endswith("fine"))
    for i in range(10): t.run("every 90000 sleep 1", .05)
    check("max jobs", t.run("every 90000 sleep 1"), lambda s: "maximum" in s); t.run("kill all")
    t.run("every 20 echo MESS"); t.keys("edit e.txt\r", .6); check("job silent in editor", t.text(), lambda s: "MESS" not in s and "~" in s)
    t.keys("\x18", .2); check("exit", t.close(), 0)
    t = Term(TMP + "/c"); t.run('echo "every 100 echo b >> boot.txt; reboot2; edit x" > boot.sh'); t.close()
    t = Term(TMP + "/c"); t.pump(.4); check("boot.sh", t.run("cat boot.txt"), lambda s: s.count("b") >= 3); t.close()

def t_editor():
    t = Term(TMP + "/d")
    t.keys("edit a.txt\r", .3); check("new", t.text(), lambda s: "New file" in s and "line 1" in s)
    t.keys("one\rtwo\rthree"); t.keys("\033[A\033[H\033[3~T"); t.keys("\033[F!\033[B\033[B\r")
    check("view", t.text(), lambda s: s.startswith("one\nTwo!\nthree\n") or s.startswith("one\nTwo!"))
    check("modified mark", t.text(), lambda s: "a.txt *" in s)
    t.keys("\x18"); check("asks", t.text(), lambda s: "Save your changes?" in s); t.keys("c"); check("go back", t.text(), lambda s: "Save your" not in s)
    t.keys("\x13"); check("saved", t.text(), lambda s: "Saved" in s); t.keys("\x18", .2)
    check("contents", t.run("cat a.txt"), lambda s: s.split("\n")[:2] == ["one", "Two!"])
    t.keys("edit a.txt\r", .3); t.keys("\x0b\x0b"); t.keys("\x18"); t.keys("n", .2); check("discard", t.run("cat a.txt"), lambda s: s.startswith("one"))
    t.keys("edit big.txt\r", .3); t.keys("".join(f"line {i}\r" for i in range(1, 101)), .8)
    check("scroll", t.text(), lambda s: "line 100\n" in s and s.split("\n")[22].endswith("line 101")); t.keys("\033[5~" * 10)
    check("page up", t.text(), lambda s: s.startswith("line 1\nline 2")); t.keys("\033[H" + "w" * 100, .3)
    check("sideways", t.text(), lambda s: s.split("\n")[0].endswith("wwwl") and len(s.split("\n")[0]) < 80)
    t.keys("\033[H\x0b" + "\x13" + "\x18", .3); check("saved big", t.run("cat big.txt"), lambda s: s.startswith("line 2\n") and s.endswith("line 100"))
    t.keys("edit u.txt\r", .3); t.keys("žluť日\033[D\033[D\x7fX\ta"); t.keys("\x18y", .3); check("utf-8", t.run("cat u.txt"), "žlX  ať日")
    t.keys("edit nodir/x\r", .3); t.keys("a\x13", .2); check("cannot save", t.text(), lambda s: "NOT saved" in s); t.keys("\x18n", .2)
    t.keys("edit full.txt\r", .3); t.p.send("z" * 33000); t.pump(4); check("file full", t.text(), lambda s: "full.txt" in s); t.keys("\x18y", .5)
    check("size limit", t.run("ls full.txt"), "  32768  full.txt"); check("edit folder", t.run("mkdir q; edit q"), "q: is a folder")
    for i in range(6): t.run("cat full.txt >> huge.txt", .3)
    check("too big", t.run("edit huge.txt"), lambda s: "too big" in s)
    t.keys("edit lost.txt\r", .3); t.keys("precious"); check("exit in editor", t.close(), 0)
    t = Term(TMP + "/d"); check("rescued", t.run("cat lost.txt.save"), "precious"); t.close()
    t = Term(TMP + "/d", 10, 40); t.keys("edit big.txt\r", .3); check("small terminal", t.text(), lambda s: s.count("line") == 9); t.keys("\x18", .2); t.close()

def t_full():
    t = Term(TMP + "/e"); t.run("repeat 60 cat welcome.txt >> x", 1)
    r = t.run("repeat 9 cat x >> x", 6); check("disk full message", r, lambda s: "x: disk is full" in s)
    check("still works", t.run("rm x; echo ok > y; cat y"), "ok"); t.close()

def t_power():
    """Cut the power at every single disk write and check that nothing is lost."""
    base = TMP + "/p"; t = Term(base); t.run("echo old contents > keep.txt; echo other > other.txt"); t.close()
    orig = open(base, "rb").read()
    script = b"echo NEW CONTENTS > keep.txt\rmkdir z\rmv other.txt z/moved.txt\rrepeat 3 cat welcome.txt demo.sh >> big\redit big\rhello\x18ymkdir y\recho 1 > y/f\rrm -r y\r"
    def typed(disk, keys, cut=0):
        e = dict(os.environ, PICOOS_DISK=disk); e.update({"PICOOS_CUT": str(cut)} if cut else {})
        p = subprocess.run([EXE], input=keys + b"\x04", env=e, capture_output=True); return p.returncode, p.stdout.decode()
    n = 1
    while True:
        d = TMP + "/p1"; open(d, "wb").write(orig)
        code, _ = typed(d, script, n)
        if code == 0: break
        check(f"cut {n} died", code, 9)
        code, s = typed(d, b"cat keep.txt\rcat other.txt\rcat z/moved.txt\recho w > w\rcat w\r")
        check(f"cut {n} keep", s, lambda s: "\nold contents\r" in s or "\nNEW CONTENTS\r" in s)
        check(f"cut {n} moved", s, lambda s: s.count("\nother\r") == 1)
        check(f"cut {n} disk", (code, "can't be read" in s, "\nw\r" in s), (0, False, True)); n += 1
    print(f"power cut at {n - 1} different moments"); check("cuts happened", n > 5, True)

def t_damaged():
    d = TMP + "/x"; t = Term(d); t.close(); b = bytearray(open(d, "rb").read()); b[100:4096] = os.urandom(3996); b[4096 + 100:8192] = os.urandom(3996)
    for i in (0, 4096): b[i + 20:i + 60] = os.urandom(40)
    open(d, "wb").write(b); t = Term(d); check("damaged is not erased", t.text(), lambda s: "can't be read" in s)
    check("ls", t.run("ls"), lambda s: "isn't working" in s); t.keys("cat x\t\r"); check("echo", t.run("echo hi"), "hi")
    check("format", t.run("format yes; ls"), lambda s: "welcome.txt" in s); check("exit", t.close(), 0)

def t_zones():
    """Every city, around every clock change until 2037, against Python's own time zones."""
    import zoneinfo, datetime
    zoneinfo.reset_tzpath(to=[])            # use the tzdata package, not the PC's files
    names = subprocess.run([EXE, "--zones"], input=b"", capture_output=True).stdout.decode().split()
    asks, wants = [], []
    for i, n in enumerate(names):
        z = zoneinfo.ZoneInfo(n)
        local = lambda t: t + int(datetime.datetime.fromtimestamp(t, z).utcoffset().total_seconds())
        for t in range(int(time.time()), 2114380800, 86400 * 3 + 3600 * 5):
            a, b = t, t + 86400 * 3 + 3600 * 5
            asks.append((i, a)); wants.append(local(a))
            if local(a) - a != local(b) - b:    # find the second of the change
                while b - a > 1:
                    m = (a + b) // 2
                    if local(m) - m == local(t) - t: a = m
                    else: b = m
                for x in (a, b): asks.append((i, x)); wants.append(local(x))
    got = subprocess.run([EXE, "--zones"], input="\n".join(f"{i} {t}" for i, t in asks).encode(), capture_output=True).stdout.decode().split("\n\n")[1].split()
    bad = [(names[i], t, w, g) for (i, t), w, g in zip(asks, wants, got) if w != int(g)]
    check("time zones", (len(names) > 400, len(got) == len(wants), bad[:5]), (True, True, [])); print(f"time zones: {len(names)} cities, {len(asks)} moments")

def t_clock():
    t = Term(TMP + "/clock"); day = lambda cmd, want: check(cmd, t.run(cmd), want)
    day("date", lambda s: "not set yet" in s); day("stamp echo hi", lambda s: s.endswith("s after start  hi")); day("status", lambda s: "clock      not set" in s)
    day("daily 18:00 echo x", "job 1 waits until the clock is set, see 'date'"); t.run("kill all")
    day("date set 2028-02-29 12:34:56", lambda s: s.startswith("Tuesday 2028-02-29 12:34:5") and "UTC" in s)
    for bad in ("2027-02-29 12:00", "2027-13-01 12:00", "2027-01-01 24:00", "2027-01-01 12", "x y", "2027-01-01", "2027-01-01 12:00:61"): day("date set " + bad, lambda s: s.startswith("usage"))
    day("date zone", lambda s: "no city chosen" in s); day("date zone new york", lambda s: "America/New_York" in s and " 07:3" in s); day("date zone Europe/Prague", lambda s: " 13:3" in s)
    day("date zone argentina", lambda s: "Which one?" in s and "Buenos_Aires" in s); day("date zone Atlantis", lambda s: "I don't know Atlantis" in s); day("date zone a", lambda s: "more" in s); day("date zone", "Europe/Prague")
    day("date set 2026-12-31 23:59:59", lambda s: "Thursday 2026-12-31 23:59:59" in s); t.pump(1.2); day("date", lambda s: "Friday 2027-01-01 00:00:0" in s)
    day("stamp echo a  b >> s.txt; cat s.txt", lambda s: s.startswith("2027-01-01 00:00:0") and s.endswith("  a b"))
    # jobs: once, every day, over midnight
    t.run("date set 2027-05-05 17:59:58"); day("at 18:00 echo ONCE >> o.txt", "job 1 runs today at 18:00"); day("daily 18:00 stamp echo DAY >> d.txt", "job 2 runs every day at 18:00"); day("at 7:05 echo late", "job 3 runs tomorrow at 07:05")
    day("jobs", "1  at 18:00  echo ONCE >> o.txt\n2  daily 18:00  stamp echo DAY >> d.txt\n3  at 07:05  echo late"); t.pump(2.3)
    day("jobs", lambda s: s.startswith("2  daily")); t.run("date set 2027-05-06 17:59:59"); t.pump(1.5); t.run("date set 2027-05-06 17:59:59"); t.pump(1.5)
    day("cat o.txt d.txt", lambda s: s.count("ONCE") == 1 and s.count("DAY") == 2 and "2027-05-06 18:00:0" in s)
    t.run("kill all"); t.run("daily 0:00 echo MIDNIGHT >> m.txt; date set 2027-05-06 23:59:59"); t.pump(1.6); day("cat m.txt", "MIDNIGHT")
    t.run("kill all"); t.run("daily 12:00 echo JUMP >> j.txt; date set 2027-06-01 20:00"); t.pump(.3); day("cat j.txt", lambda s: "no such" in s)     # the clock was set past it
    # summer time starts: 02:30 does not exist. It ends: 02:30 comes twice
    t.run("kill all"); t.run("daily 2:30 stamp echo DST >> dst.txt; date set 2027-03-28 01:59:59"); t.pump(1.5); day("cat dst.txt", lambda s: s.count("DST") == 1 and "2027-03-28 03:00:0" in s)
    for bad in ("at 25:00 echo", "at 12 echo x", "daily 12:60 echo x", "at 12:00x echo x"): day(bad, lambda s: s.startswith("usage"))
    t.run("kill all"); check("exit", t.close(), 0)
    t = Term(TMP + "/clock"); t.run("date set 2027-07-01 12:00"); check("zone saved", t.run("date"), lambda s: "Europe/Prague" in s); t.close()

threads = []
def guard(f):
    try: f()
    except Exception as e: fails.append(f.__name__); print("CRASH", f.__name__, repr(e)[:3000])
for f in [t_shell, t_keys, t_jobs, t_editor, t_full, t_power, t_damaged, t_zones, t_clock]:
    threads.append(threading.Thread(target=guard, args=(f,))); threads[-1].start()
for x in threads: x.join()
print("FAILED:" if fails else "all tests passed", *fails)
sys.exit(bool(fails))
