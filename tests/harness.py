"""Test harness: starts real tracker/client processes, drives them through stdin
and inspects their output. Build both binaries (make) before running tests.

    python3 tests/test_basic.py    # commands, sync, all file types, multi-peer
    python3 tests/test_faults.py   # tracker crash/restart, partition, corrupt/dead/hung peers
    python3 tests/test_large.py    # ~1GB file, two concurrent downloaders, memory usage

Scratch data goes to $P2P_TEST_DIR (default /tmp/p2p_test_run). Ports 9000-9001
(trackers) and 6001-6005 (clients) must be free.
"""
import os, shutil, signal, subprocess, time

PROJ = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TRACKER = os.path.join(PROJ, "tracker", "tracker")
CLIENT = os.path.join(PROJ, "client", "client")
ROOT = os.environ.get("P2P_TEST_DIR", "/tmp/p2p_test_run")
BASE = os.path.join(ROOT, "run")
SAMPLES = os.path.join(ROOT, "files")
os.makedirs(SAMPLES, exist_ok=True)


def make_samples():
    """Sample files of different types and sizes (text, binary, image, video, executable, archive)."""
    os.makedirs(SAMPLES, exist_ok=True)
    def rnd(name, n):
        p = os.path.join(SAMPLES, name)
        if not os.path.exists(p):
            with open(p, "wb") as f:
                f.write(os.urandom(n))
    with open(os.path.join(SAMPLES, "small.txt"), "w") as f:
        f.write("hello peer to peer\n")
    open(os.path.join(SAMPLES, "empty.txt"), "w").close()
    rnd("exact512k.bin", 512 * 1024)
    rnd("over512k.bin", 512 * 1024 + 1)
    rnd("random50m.bin", 50 * 1024 * 1024)
    with open(os.path.join(SAMPLES, "numbers.txt"), "w") as f:
        f.write("".join(f"{i}\n" for i in range(1, 300001)))
    shutil.copy(CLIENT, os.path.join(SAMPLES, "program.exe"))
    subprocess.run(["tar", "czf", os.path.join(SAMPLES, "archive.tar.gz"), "-C", PROJ,
                    "tracker/src", "client/src"], check=True)
    # media: use the repo's samples if present, otherwise random stand-ins
    for src, dst, n in (("client/sample.mp4", "video.mp4", 2848208), ("client/sample.jpg", "image.jpg", 22324)):
        s = os.path.join(PROJ, src)
        if os.path.exists(s):
            shutil.copy(s, os.path.join(SAMPLES, dst))
        else:
            rnd(dst, n)


class Proc:
    def __init__(self, name, argv, cwd):
        self.name = name
        os.makedirs(cwd, exist_ok=True)
        self.log = os.path.join(cwd, name + ".log")
        self.logf = open(self.log, "wb")
        self.p = subprocess.Popen(argv, cwd=cwd, stdin=subprocess.PIPE, stdout=self.logf,
                                  stderr=subprocess.STDOUT, bufsize=0)
        self.cwd = cwd

    def out(self):
        with open(self.log, "rb") as f:
            return f.read().decode(errors="replace")

    def send(self, line, wait=0.4):
        before = len(self.out())
        self.p.stdin.write((line + "\n").encode())
        self.p.stdin.flush()
        time.sleep(wait)
        return self.out()[before:]

    def wait_for(self, text, timeout=60, start=0):
        t = time.time()
        while time.time() - t < timeout:
            if text in self.out()[start:]:
                return True
            time.sleep(0.2)
        return False

    def kill(self, sig=signal.SIGKILL):
        if self.p.poll() is None:
            self.p.send_signal(sig)
            self.p.wait()

    def alive(self):
        return self.p.poll() is None


def tracker_info(path, ports=(9000, 9001)):
    with open(path, "w") as f:
        for p in ports:
            f.write(f"127.0.0.1:{p}\n")


def setup(clean=True):
    for b in (TRACKER, CLIENT):
        if not os.path.exists(b):
            raise SystemExit(f"{b} not built - run make in tracker/ and client/")
    subprocess.run(["pkill", "-9", "-f", f"^({TRACKER}|{CLIENT}) "])  # leftovers from a killed run
    time.sleep(0.3)
    if clean and os.path.exists(BASE):
        shutil.rmtree(BASE)
    os.makedirs(BASE, exist_ok=True)
    make_samples()
    info = os.path.join(BASE, "tracker_info.txt")
    tracker_info(info)
    return info


def tracker(no, info):
    return Proc(f"tracker{no}", [TRACKER, info, str(no)], os.path.join(BASE, f"t{no}"))


def client(name, port, info):
    return Proc(name, [CLIENT, f"127.0.0.1:{port}", info], os.path.join(BASE, name))


results = []


def check(label, cond, detail=""):
    results.append((label, bool(cond)))
    print(("PASS " if cond else "FAIL ") + label + ("" if cond else "  :: " + detail.strip()[-600:]))
    return cond


def same(a, b):
    return subprocess.run(["cmp", "-s", a, b]).returncode == 0
