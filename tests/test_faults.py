import os, time, sys, signal, subprocess
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import *

F = SAMPLES
BIG = F + "/big400m.bin"
if not os.path.exists(BIG):
    subprocess.run(["head", "-c", str(400 * 1024 * 1024), "/dev/urandom"], stdout=open(BIG, "wb"))

info = setup()
t1 = tracker(1, info); t2 = tracker(2, info)
time.sleep(1.5)
A = client("A", 6001, info); B = client("B", 6002, info); C = client("C", 6003, info)
time.sleep(1)
for c, u in ((A, "alice"), (B, "bob"), (C, "carol")):
    c.send(f"create_user {u} p"); c.send(f"login {u} p")
A.send("create_group g"); B.send("join_group g"); C.send("join_group g")
A.send("accept_request g bob"); A.send("accept_request g carol")

# ===== 1. tracker 1 dies; idle clients fail over through heartbeat
A.send(f"upload_file g {F}/video.mp4", wait=0.5)
t1.kill()
time.sleep(5)
check("A noticed and switched to tracker 2", "switched to tracker 2" in A.out(), A.out()[-300:])
r = B.send("list_files g")
check("B still works after tracker 1 died", "video.mp4" in r and "1 online" in r, r)
B.send(f"download_file g video.mp4 {B.cwd}/v.mp4", wait=1)
check("download works with only tracker 2", same(F + "/video.mp4", B.cwd + "/v.mp4"))
check("new user created while T1 down", "created" in C.send("create_user dave p"))

# ===== 2. tracker 1 restarts with empty memory and recovers state from tracker 2
t1 = tracker(1, info)
time.sleep(3)
check("T1 received snapshot from T2", t2.out().count("linked to tracker 1") >= 2 and "receiving updates from tracker 2" in t1.out(), t1.out())
t2.kill()
time.sleep(5)
r = C.send("list_files g")
check("after T2 dies, T1 (restarted) has groups/files", "video.mp4" in r, r)
check("T1 knows user created while it was down", "Invalid" not in C.send("login dave p"))
check("sessions intact on T1 (still logged in)", "Already logged in" in C.send("login carol p"))
t2 = tracker(2, info)
time.sleep(3)

# ===== 3. partition: T2 frozen, changes on T1, T2 resumes and catches up
t2.p.send_signal(signal.SIGSTOP)
A.send("create_group frozen_test")
time.sleep(8)
t2.p.send_signal(signal.SIGCONT)
time.sleep(4)
t1.kill()        # force clients onto T2
time.sleep(5)
r = A.send("list_groups")
check("T2 caught up after being frozen", "frozen_test" in r, r)
t1 = tracker(1, info)
time.sleep(3)

# ===== 4. corrupt seeder: A's copy is corrupted, C must fetch bad pieces from B
A.send(f"upload_file g {F}/numbers.txt", wait=0.5)
B.send(f"download_file g numbers.txt {B.cwd}/n.txt", wait=1.5)
corrupt = A.cwd + "/numbers_corrupt.txt"
# make A serve corrupted data: register a copy, then flip bytes in it
subprocess.run(["cp", F + "/numbers.txt", corrupt])
A.send("stop_share g numbers.txt")
A.send("leave_group g"); A.send("join_group g"); B.send("accept_request g alice")  # bob is owner now
# A re-uploads (same content -> same hashes), then the file is corrupted on disk
os.rename(corrupt, A.cwd + "/numbers.txt")
A.send(f"upload_file g {A.cwd}/numbers.txt", wait=0.5)
with open(A.cwd + "/numbers.txt", "r+b") as f:
    for off in range(0, 1988895, 300000):
        f.seek(off); f.write(b"XXXXXXXX")
start = len(C.out())
C.send(f"download_file g numbers.txt {C.cwd}/n.txt", wait=4)
out = C.out()[start:]
check("corrupt pieces detected", "failed SHA1 check" in out, out)
check("download still correct (re-fetched from honest peer)", same(F + "/numbers.txt", C.cwd + "/n.txt"), out)

# ===== 5. seeder killed mid-download, other seeder finishes it
A.send(f"upload_file g {BIG}", wait=6)
B.send(f"download_file g big400m.bin {B.cwd}/big.bin")
B.wait_for("big400m.bin -> ", timeout=120)
start = len(C.out())
C.send(f"download_file g big400m.bin {C.cwd}/big.bin", wait=0.0)
time.sleep(0.4)
A.kill()
C.wait_for("big400m.bin", timeout=120, start=start + 60)
time.sleep(1)
out = C.out()[start:]
check("download survives seeder crash", "[C] [g] big400m.bin" in out and same(BIG, C.cwd + "/big.bin"), out)
os.remove(C.cwd + "/big.bin")

# ===== 6. sole seeder dies mid-download -> clean failure, no hang
A = client("A2", 6004, info); A.send("login alice p")
os.remove(B.cwd + "/big.bin")
SOLO = F + "/solo400m.bin"
if not os.path.exists(SOLO): os.link(BIG, SOLO)
A.send(f"upload_file g {SOLO}", wait=6)
start = len(C.out())
C.send(f"download_file g solo400m.bin {C.cwd}/big2.bin", wait=0.0)
time.sleep(0.3)
A.kill()
ok = C.wait_for("[F] [g] solo400m.bin", timeout=60, start=start)
check("sole seeder gone -> download marked failed", ok, C.out()[start:])
check("show_downloads shows [F]", "[F] [g] solo400m.bin" in C.send("show_downloads"))

# ===== 7. hung (SIGSTOPped) peer: download completes via the other peer
A = client("A3", 6005, info); A.send("login alice p")
A.send(f"upload_file g {F}/random50m.bin", wait=1.5)
B.send(f"download_file g random50m.bin {B.cwd}/r.bin", wait=2)
A.p.send_signal(signal.SIGSTOP)
start = len(C.out())
C.send(f"download_file g random50m.bin {C.cwd}/r.bin", wait=0.0)
ok = C.wait_for("random50m.bin ->", timeout=90, start=start)
check("hung peer skipped, download completes", ok and same(F + "/random50m.bin", C.cwd + "/r.bin"), C.out()[start:])
A.p.send_signal(signal.SIGCONT)

# ===== 8. tracker console quit
r = t1.send("quit", wait=1)
check("tracker 'quit' exits", not t1.alive(), t1.out())

for p in (A, B, C, t1, t2): p.kill()
for f in (C.cwd + "/big2.bin", BIG, SOLO):
    if os.path.exists(f): os.remove(f)
print(f"\n{sum(ok for _, ok in results)}/{len(results)} passed")
