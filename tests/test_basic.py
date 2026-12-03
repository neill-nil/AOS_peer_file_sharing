import os, time, sys
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import *

F = SAMPLES
info = setup()
t1 = tracker(1, info); t2 = tracker(2, info)
time.sleep(1.5)
A = client("A", 6001, info)
time.sleep(0.5)
# B and C connect to tracker 2 only, to prove trackers are synchronised
info2 = os.path.join(BASE, "info_t2_first.txt"); tracker_info(info2, (9001, 9000))
B = client("B", 6002, info2); C = client("C", 6003, info2)
time.sleep(1)

# ---- user / group management + error cases
check("cmd before login rejected", "ERROR" in A.send("create_group g1"))
check("create_user", "created" in A.send("create_user alice pa"))
check("duplicate user rejected", "already exists" in B.send("create_user alice x"))
check("bad password", "Invalid credentials" in A.send("login alice wrong"))
check("login", "Login successful" in A.send("login alice pa"))
check("double login same conn", "Already logged in" in A.send("login alice pa"))
B.send("create_user bob pb"); C.send("create_user carol pc")
check("user created on T1 visible on T2 (login via T2)", "Login successful" in B.send("login bob pb"))
C.send("login carol pc")
check("same user from another client rejected", "another client" in C.send("login bob pb") or "Already" in C.send("login bob pb"))
check("create_group", "created" in A.send("create_group g1"))
check("duplicate group rejected", "already exists" in B.send("create_group g1"))
check("list_groups (synced to T2)", "g1 (owner: alice" in B.send("list_groups"))
check("join_group", "Join request sent" in B.send("join_group g1"))
C.send("join_group g1")
check("list_requests non-owner rejected", "Only the group owner" in B.send("list_requests g1"))
r = A.send("list_requests g1")
check("list_requests owner sees bob+carol (synced from T2)", "bob" in r and "carol" in r, r)
check("accept_request", "added" in A.send("accept_request g1 bob"))
check("accept unknown request", "No pending request" in A.send("accept_request g1 zed"))
A.send("accept_request g1 carol")
check("non-member list_files rejected", "not a member" in B.send("list_files nogroup") or "does not exist" in B.send("list_files nogroup"))

# ---- upload many file types from A, download to B
files = ["small.txt", "empty.txt", "exact512k.bin", "over512k.bin", "image.jpg", "video.mp4",
         "program.exe", "archive.tar.gz", "numbers.txt", "random50m.bin"]
for f in files:
    r = A.send(f"upload_file g1 {F}/{f}", wait=0.3 if "50m" not in f else 1.5)
    check(f"upload {f}", "shared in g1" in r, r)
check("upload missing file", "ERROR" in A.send("upload_file g1 /nonexistent/x"))
check("upload non-member", "ERROR" in A.send(f"upload_file nogrp {F}/small.txt"))
r = B.send("list_files g1")
check("list_files on T2 shows all", all(f in r for f in files), r)

os.makedirs(B.cwd + "/dl", exist_ok=True)
for f in files:
    B.send(f"download_file g1 {f} dl", wait=0.1)
ok = B.wait_for("random50m.bin -> ", timeout=60)
time.sleep(1)
for f in files:
    check(f"B download {f} identical", same(f"{F}/{f}", f"{B.cwd}/dl/{f}"))
r = B.send("show_downloads")
check("show_downloads all [C]", r.count("[C]") == len(files), r)
check("download nonexistent file", "No such file" in B.send("download_file g1 nofile.txt dl"))

# ---- multi-peer: C downloads from A and B (B became seeder after download)
r = C.send("download_file g1 random50m.bin " + C.cwd + "/r.bin", wait=0.2)
check("C sees 2 peers for random50m", "from 2 peer(s)" in r, r)
C.wait_for("random50m.bin -> ", timeout=60)
check("C download from 2 peers identical", same(f"{F}/random50m.bin", C.cwd + "/r.bin"))

# ---- download to explicit file path + concurrency of several files
C.send(f"download_file g1 video.mp4 {C.cwd}/myvideo.mp4", wait=0.05)
C.send(f"download_file g1 numbers.txt {C.cwd}", wait=0.05)
C.send(f"download_file g1 archive.tar.gz {C.cwd}", wait=0.05)
time.sleep(4)
check("concurrent: video", same(f"{F}/video.mp4", C.cwd + "/myvideo.mp4"))
check("concurrent: numbers", same(f"{F}/numbers.txt", C.cwd + "/numbers.txt"))
check("concurrent: archive", same(f"{F}/archive.tar.gz", C.cwd + "/archive.tar.gz"))

# ---- stop_share / logout semantics
check("stop_share by non-sharer", "not sharing" in C.send("stop_share g1 small.txt"))
check("stop_share", "Stopped sharing" in A.send("stop_share g1 small.txt"))
r = C.send("list_files g1")
check("small.txt still listed (bob seeds it)", "small.txt" in r, r)
B.send("stop_share g1 small.txt")
check("file removed when last sharer stops", "small.txt" not in C.send("list_files g1"))

check("logout", "Logged out" in A.send("logout"))
r = C.send("list_files g1")
check("A's files show fewer online seeders after logout", "image.jpg  (22324 bytes, 1 online" in r, r)
A.send("login alice pa")
r = C.send("list_files g1")
check("sharing resumes after login", "image.jpg  (22324 bytes, 2 online" in r, r)

# ---- leave group / ownership transfer
r = A.send("leave_group g1")
check("owner leaves -> ownership transferred", "new owner is bob" in r, r)
check("new owner visible on T2", "owner: bob" in C.send("list_groups"))
check("ex-member can't list files", "not a member" in A.send("list_files g1"))

for p in (A, B, C, t1, t2): p.kill()
print(f"\n{sum(ok for _, ok in results)}/{len(results)} passed")
