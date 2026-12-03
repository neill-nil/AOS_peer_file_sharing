import os, time, sys, subprocess
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import *

F = SAMPLES
GB = F + "/onegig.bin"
if not os.path.exists(GB):
    subprocess.run(["head", "-c", str(1000 * 1024 * 1024), "/dev/urandom"], stdout=open(GB, "wb"))

def hwm(p):
    for line in open(f"/proc/{p.p.pid}/status"):
        if line.startswith("VmHWM"):
            return line.split()[1] + " kB"

info = setup()
t1 = tracker(1, info); t2 = tracker(2, info)
time.sleep(1.5)
A = client("A", 6001, info); B = client("B", 6002, info); C = client("C", 6003, info)
time.sleep(1)
for c, u in ((A, "alice"), (B, "bob"), (C, "carol")):
    c.send(f"create_user {u} p"); c.send(f"login {u} p")
A.send("create_group g"); B.send("join_group g"); C.send("join_group g")
A.send("accept_request g bob"); A.send("accept_request g carol")

t = time.time()
A.send(f"upload_file g {GB}", wait=0)
A.wait_for("shared in g", timeout=120)
print(f"hashing+upload of 1000MB took {time.time() - t:.1f}s")

t = time.time()
B.send(f"download_file g onegig.bin {B.cwd}/x.bin", wait=0.25)
r = C.send(f"download_file g onegig.bin {C.cwd}/x.bin", wait=0.5)
print("C:", r.strip().splitlines()[-1])
print("B progress:", B.send("show_downloads").strip())
B.wait_for("onegig.bin ->", timeout=300); C.wait_for("onegig.bin ->", timeout=300)
print(f"both downloads finished in {time.time() - t:.1f}s")
check("C started while B partial -> 2 peers", "from 2 peer(s)" in r, r)
check("B 1GB identical", same(GB, B.cwd + "/x.bin"))
check("C 1GB identical", same(GB, C.cwd + "/x.bin"))
print("peak RSS  A:", hwm(A), " B:", hwm(B), " C:", hwm(C), " T1:", hwm(t1))
print(B.out()[-300:]); print(C.out()[-300:])
for p in (A, B, C, t1, t2): p.kill()
os.remove(B.cwd + "/x.bin"); os.remove(C.cwd + "/x.bin"); os.remove(GB)
print(f"\n{sum(ok for _, ok in results)}/{len(results)} passed")
