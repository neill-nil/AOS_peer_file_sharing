# Peer-to-Peer Distributed File Sharing System

Users form groups and share files inside those groups. Two **trackers** keep the metadata (users, groups, files, piece hashes, who is online). The **clients** move the actual file data directly between each other, downloading different 512 KB pieces from several peers at once and checking every piece with SHA1.

Written in C++17 using POSIX sockets, pthreads and OpenSSL (for SHA1 only). It does not use `system()`, `exec*()`, `popen()` or `<filesystem>`.

---

## 1. Build and run

Requirements: `g++` (C++17), `make`, OpenSSL headers (`libssl-dev`).

```bash
cd tracker && make      # builds ./tracker
cd ../client && make    # builds ./client
```

`tracker_info.txt` has one `ip:port` line per tracker:

```
127.0.0.1:9000
127.0.0.1:9001
```

Start the two trackers in separate terminals (inside `tracker/`):

```bash
./tracker tracker_info.txt 1
./tracker tracker_info.txt 2
```

Type `quit` in a tracker console to stop that tracker.

Start each client with the address its peer server should listen on (inside `client/`):

```bash
./client 127.0.0.1:6001 tracker_info.txt
./client 127.0.0.1:6002 tracker_info.txt
```

A client connects to the first tracker it can reach. If that tracker goes down, the client switches to the other one on its own.

### Client commands

| Command | Notes |
|---|---|
| `create_user <user_id> <password>` | |
| `login <user_id> <password>` | the client sends its peer address along with the login |
| `create_group <group_id>` | creator becomes the owner |
| `join_group <group_id>` | sends a request to the owner |
| `leave_group <group_id>` | also stops sharing your files in that group; if the owner leaves, ownership passes on |
| `list_groups` | |
| `list_requests <group_id>` | owner only |
| `accept_request <group_id> <user_id>` | owner only |
| `upload_file <group_id> <file_path>` | file is hashed locally; only metadata goes to the tracker |
| `list_files <group_id>` | shows size and the number of online seeders |
| `download_file <group_id> <file_name> <destination_path>` | destination may be a directory or a full file path; runs in the background |
| `show_downloads` | `[D]` downloading (with progress), `[C]` completed, `[F]` failed (with reason) |
| `stop_share <group_id> <file_name>` | |
| `logout` | your files stop being offered until you log in again |
| `quit` | exits the client (the tracker treats the disconnect as a logout) |

---

## 2. Architecture

```
            TCP sync (ops + snapshot)
  tracker 1  <-------------------->  tracker 2
      ^  metadata requests               ^
      |  (framed text)                   |
  client A ----------------------- client B ---- client C
           \____ GET_PIECE (direct, client to client) ___/
```

### Tracker (`tracker/`)

| File | Responsibility |
|---|---|
| `net.cpp` | message framing (`send_msg` / `recv_msg`), connect with timeout |
| `state.cpp` | in-memory state, `apply_op()`, `snapshot_ops()` |
| `user.cpp` | user, session and group commands |
| `file.cpp` | file metadata commands |
| `sync.cpp` | tracker-to-tracker replication over TCP |
| `tracker.cpp` | accept loop, one thread per connection, command dispatch |
| `main.cpp` | argument parsing, `quit` console |

### Client (`client/`)

| File | Responsibility |
|---|---|
| `main.cpp` | command line, tracker connection with failover, heartbeat |
| `hash_utils.cpp` | streaming SHA1 of pieces and of the whole file |
| `peer.cpp` | registry of locally shared files and pieces, peer server |
| `download_manager.cpp` | multi-peer, multi-file download engine |

---

## 3. Key algorithms

### 3.1 Tracker synchronisation

Every change to tracker state is written as a one-line **op**, for example `CREATE_USER alice pw`, `ACCEPT g1 bob` or `UPLOAD g1 f.txt alice <size> <sha1> <n> <piece hashes…>`. A command first checks its arguments against local state, then calls `commit(op)`. `commit` applies the op locally through `apply_op()` and queues it for the other tracker. The receiving tracker runs the same `apply_op()`, so both trackers execute exactly the same logic.

Each tracker keeps one outgoing TCP link to the other tracker:

1. It connects and sends `TRACKER_SYNC <tracker_no> <instance_id>`.
2. It sends a **snapshot**: the whole current state, written as ops. The snapshot is taken and live queueing is turned on while holding the state lock, so no op is lost or sent twice.
3. It then streams each new op as it is committed. When idle, it sends a `NOP` every 2 s so a dead peer is noticed.

Recovery works like this:

- **Peer down:** ops for it are dropped. When the link comes back, the snapshot carries everything the peer missed.
- **Peer restarted:** it reconnects with a new `instance_id`. The surviving tracker sees this and resets its own outgoing link, which immediately pushes its snapshot, so the restarted tracker rebuilds its full state within about a second.
- **Ops are idempotent** (create-if-absent, set insert/erase), so applying a snapshot on top of existing state is safe.
- **Login state:** each tracker includes in its snapshot only the logins whose client is connected to *it*. A `LOGOUT` that arrives from the other tracker is ignored if the user is currently connected here, which happens when a client fails over.

### 3.2 Client failover

All tracker requests go through `tracker_request()`, which holds a mutex around the single tracker socket. When a send or receive fails, or times out after 10 s, the client connects to the next tracker, logs in again with the remembered credentials, and retries the request. A heartbeat thread sends `ping` every 3 s, so even an idle client moves to the surviving tracker and its files stay reachable.

### 3.3 Downloads and piece selection

- The destination file is created at its full size (`ftruncate`). Up to 4 worker threads per download write pieces into it with `pwrite()` at offset `index × 512 KB`. Workers write disjoint ranges, so file I/O needs no lock.
- **Piece selection is random** among pieces that are neither done nor being fetched. This way, clients downloading the same file early on hold *different* pieces and can serve each other.
- **Peer selection** starts at `peers[index % n]`, which spreads consecutive pieces over all peers. Peers that have failed three times (connection error, timeout, bad data) are moved to the end of the list.
- **Integrity:** every piece's SHA1 is checked as soon as it arrives. A corrupt piece earns the peer a strike and is fetched again from the *next* peer. After the last piece, the SHA1 of the whole file is checked before the download is marked `[C]`.
- **Partial seeding:** as soon as the first piece is verified, the client calls `announce_seeder` and starts serving the pieces it has. If a peer is asked for a piece it doesn't have yet, it answers `E` and the downloader moves on to the next peer.
- **Failure handling:** when nobody can supply a piece, the peer list is refreshed from the tracker. A download is marked `[F]` if one piece fails 8 rounds, or if no valid piece arrives from anyone for 15 s. In that case the partial file is withdrawn from sharing.
- **Memory** stays at one 512 KB buffer per worker, whatever the file size. In testing, a 1 GB download peaked at about 15 MB RSS.

---

## 4. Data structures

### Tracker (`state.hpp`)

All of this is guarded by a single mutex. Every command is a few map operations, so one lock is simple and makes each command atomic with respect to incoming sync ops.

| Structure | Purpose |
|---|---|
| `map<string,string> users` | user → password |
| `map<string,string> online` | logged-in user → peer `ip:port` |
| `map<string,uint64_t> local_sessions` | users connected to *this* tracker → session id. The id stops a stale connection from logging out a newer one. |
| `map<string,Group> groups` | `Group { owner, set members, set requests, map<string,FileInfo> files }`. Sets are ordered, so both trackers pick the same new owner. |
| `FileInfo` | `{ size, file_hash, piece_hashes, set sharers }` |

A user stays in `sharers` while logged out, so sharing resumes automatically on the next login. `get_file_info` returns only sharers who are currently online.

### Client

| Structure | Purpose |
|---|---|
| share registry | `map<"group/file", {path, size, vector<bool> have}>`: what this client can serve |
| `Download` | piece state (pending / in flight / done), retry rounds, peer list, peer strike counts. Held in a `shared_ptr` so worker threads keep it alive. |

---

## 5. Network protocol

**Framing (every link):** `[4-byte big-endian length][payload]`. TCP is a byte stream, so `recv_all()` loops until the whole frame has arrived. This handles partial transmissions and messages that arrive glued together. Frames larger than 16 MB are rejected.

### Client → tracker

The client sends one command line per frame, and the tracker replies with one frame of text. Every failed command starts with `ERROR`.

The commands that differ from what the user types:

| Request | Reply |
|---|---|
| `login <u> <pw> <ip:port>` | text |
| `upload_file <g> <name> <size> <file_sha1> <n> <sha1_1> … <sha1_n>` | text |
| `get_file_info <g> <name>` | `OK <size> <file_sha1> <n> <sha1_1> … <sha1_n> PEERS <ip:port> …` |
| `announce_seeder <g> <name>` | text |
| `ping` | `PONG` |

### Tracker → tracker

The first frame is `TRACKER_SYNC <no> <instance_id>`. Every frame after that is one op, or `NOP` as a heartbeat.

### Client → client

| Request | Reply |
|---|---|
| `GET_PIECE <group> <file> <index>` | `O` followed by the piece bytes, or `E` followed by an error message |

Several requests can be sent over one connection.

---

## 6. Assumptions and limitations

- User ids, passwords, group ids and file names must not contain spaces; they are sent as single tokens. IP addresses in `tracker_info.txt` and on the client command line must be numeric IPv4.
- File names are unique within a group. Uploading a file with the same name and the *same* content adds you as another seeder. Uploading a *different* file under an existing name is rejected.
- Tracker state is kept in memory only. It survives as long as at least one tracker is running; if both stop, it is lost.
- After a network partition the two states are merged by union. A deletion made on one side during the partition (leave, stop_share) can come back after the merge.
- Sharing belongs to the user, not to one machine. If a user logs in from a different client that doesn't have the files, other peers get `E` replies from it and use the remaining peers instead.
- If a client and the tracker it is connected to crash at the same moment, the other tracker keeps that user marked as online. Downloaders treat the unreachable peer as failed and skip it.
- Passwords are stored and sent in plain text, as is usual for this assignment.

---

## 7. Testing

`tests/` contains a Python harness that starts real tracker and client processes, drives them through stdin, and compares every downloaded file with the original using `cmp`:

```bash
(cd tracker && make) && (cd client && make)
python3 tests/test_basic.py    # 57 checks
python3 tests/test_faults.py   # 16 checks
python3 tests/test_large.py    # 3 checks (needs about 3 GB free disk)
```

| Suite | What it covers |
|---|---|
| `test_basic` | every command and its error cases; state created on one tracker used through the other; uploading and downloading empty, sub-512 KB, exactly 512 KB, 512 KB + 1, text, image, video, executable, `.tar.gz` and 50 MB random files; a download from 2 peers; concurrent downloads of several files; stop_share, logout/login seeding, ownership hand-over |
| `test_faults` | tracker killed (idle clients fail over, downloads keep working); killed tracker restarted with empty memory and rebuilt from its peer; tracker frozen with `SIGSTOP` (partition) catches up; corrupted seeder (bad pieces detected and fetched from an honest peer); seeder killed mid-download (finished from the other seeder); only seeder killed (clean `[F]`, no hang); hung peer (skipped after timeout); tracker `quit` |
| `test_large` | about 1 GB file shared by 3 clients, the second downloader starting while the first is only partway done (partial seeding); peak memory |

Both suites were also run against ThreadSanitizer builds with no data races reported.

### Manual run (three terminals plus trackers)

```
A> create_user alice p      A> login alice p      A> create_group g1
B> create_user bob p        B> login bob p        B> join_group g1
A> accept_request g1 bob    A> upload_file g1 ../client/sample.mp4
B> list_files g1            B> download_file g1 sample.mp4 /tmp
B> show_downloads           ->  [C] [g1] sample.mp4
```

Then type `quit` in tracker 1. Both clients print `switched to tracker 2` and keep working.
