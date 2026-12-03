/*
 * Multi-peer, multi-file download engine.
 *
 * Each download gets up to MAX_WORKERS threads. A worker repeatedly:
 *   1. picks a RANDOM piece that is neither done nor being fetched,
 *   2. asks peers for it, starting at peer (piece_index % n_peers) so that
 *      consecutive pieces are spread over all peers (load balancing),
 *   3. verifies the piece's SHA1 immediately; a corrupt piece earns the peer a
 *      strike and the piece is fetched again from the NEXT peer,
 *   4. writes it at offset piece_index * 512KB with pwrite() (threads write
 *      disjoint ranges of one fd, so no lock is needed for file I/O).
 *
 * Random selection (instead of sequential) means several clients downloading
 * the same file hold different pieces early on, which makes partial seeders
 * useful to each other. Peers that fail repeatedly are skipped; when a piece
 * cannot be obtained from anyone the peer list is refreshed from the tracker,
 * and after MAX_ROUNDS failed rounds the download is marked failed. When every
 * piece is in, the SHA1 of the whole file is checked before reporting [C].
 */
#include "download_manager.hpp"
#include "hash_utils.hpp"
#include "net.hpp"
#include "peer.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <unistd.h>

using namespace std;

namespace {

const int MAX_WORKERS = 4;
const int MAX_ROUNDS = 8;    // failed attempts (over all peers) per piece before giving up
const int MAX_STRIKES = 3;   // peer failures before a peer is avoided
const int STALL_SECONDS = 15;  // no verified piece from anyone for this long -> fail

enum class State { Downloading, Completed, Failed };
enum class Fetch { Ok, NoPiece, PeerError };

struct Download {
    string group, file, dest, file_hash;
    long long size = 0;
    int pieces = 0;
    vector<string> hashes;
    int fd = -1;

    // everything below is guarded by dl_mtx
    vector<string> peers;
    map<string, int> strikes;
    vector<char> pstate;   // 0 = pending, 1 = in flight, 2 = done
    vector<int> rounds;
    int done = 0;
    int workers = 0;
    bool announced = false;
    bool refreshing = false;
    State state = State::Downloading;
    string error;
    chrono::steady_clock::time_point started;
    chrono::steady_clock::time_point last_progress;
    double seconds = 0;
};

mutex dl_mtx;
map<string, shared_ptr<Download>> downloads;  // key: group/file
DownloadHooks hooks;

long long piece_len(const Download &d, int idx) {
    return min(PIECE_SIZE, d.size - (long long)idx * PIECE_SIZE);
}

Fetch fetch_piece(const string &peer, const Download &d, int idx, string &reply) {
    string ip;
    int port;
    if (!parse_hostport(peer, ip, port)) return Fetch::PeerError;
    int fd = connect_to(ip, port, 2000);
    if (fd < 0) return Fetch::PeerError;
    set_timeouts(fd, 8);  // a hung peer costs at most 8s, then we move on
    bool ok = send_msg(fd, "GET_PIECE " + d.group + " " + d.file + " " + to_string(idx)) &&
              recv_msg(fd, reply);
    close(fd);
    if (!ok || reply.empty()) return Fetch::PeerError;
    if (reply[0] == 'E') return Fetch::NoPiece;
    if (reply[0] != 'O' || (long long)reply.size() != 1 + piece_len(d, idx)) return Fetch::PeerError;
    return Fetch::Ok;
}

bool pwrite_full(int fd, const char *buf, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pwrite(fd, buf + done, len - done, off + (off_t)done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += (size_t)n;
    }
    return true;
}

void finish(const shared_ptr<Download> &d) {
    close(d->fd);
    d->fd = -1;

    bool all = false, announced = false;
    {
        lock_guard<mutex> lk(dl_mtx);
        all = d->state == State::Downloading && d->done == d->pieces;
        announced = d->announced;
    }
    string got;
    State final_state = State::Failed;
    string err;
    if (all) {
        if (sha1_file(d->dest, got) && got == d->file_hash) final_state = State::Completed;
        else err = "whole-file SHA1 mismatch";
    }
    {
        lock_guard<mutex> lk(dl_mtx);
        if (!err.empty()) d->error = err;
        d->state = final_state;
        d->seconds = chrono::duration<double>(chrono::steady_clock::now() - d->started).count();
        if (final_state == State::Completed) d->announced = true;
    }

    if (final_state == State::Completed) {
        char secs[32];  // format locally: changing cout's flags would race with other threads
        snprintf(secs, sizeof(secs), "%.2f", d->seconds);
        cout << "\n[download] [C] [" << d->group << "] " << d->file << " -> " << d->dest << " ("
             << d->size << " bytes, " << secs << "s, SHA1 verified)" << endl;
        if (!announced && hooks.announce) hooks.announce(d->group, d->file);
    } else {
        cout << "\n[download] [F] [" << d->group << "] " << d->file << ": " << d->error << endl;
        share_remove(d->group, d->file);
        if (announced && hooks.withdraw) hooks.withdraw(d->group, d->file);
    }
    cout << "> " << flush;
}

void worker(shared_ptr<Download> d) {
    thread_local mt19937 rng(random_device{}());

    while (true) {
        int idx = -1;
        vector<string> peers;
        map<string, int> strikes;
        {
            unique_lock<mutex> lk(dl_mtx);
            if (d->state != State::Downloading || d->done == d->pieces) break;
            vector<int> pending;
            for (int i = 0; i < d->pieces; ++i)
                if (d->pstate[i] == 0) pending.push_back(i);
            if (!pending.empty()) {
                idx = pending[rng() % pending.size()];
                d->pstate[idx] = 1;
                peers = d->peers;
                strikes = d->strikes;
            }
        }
        if (idx < 0) {  // remaining pieces are in flight on other workers
            this_thread::sleep_for(chrono::milliseconds(50));
            continue;
        }

        // Rotate start position by piece index, then try good peers before
        // peers that have failed us repeatedly.
        size_t n = peers.size();
        vector<string> order;
        for (size_t k = 0; k < n; ++k) order.push_back(peers[(idx + k) % n]);
        stable_partition(order.begin(), order.end(),
                         [&](const string &p) { return strikes[p] < MAX_STRIKES; });

        bool ok = false;
        vector<string> bad;
        for (const string &p : order) {
            string reply;
            Fetch r = fetch_piece(p, *d, idx, reply);
            if (r == Fetch::Ok) {
                if (sha1_hex(reply.data() + 1, reply.size() - 1) != d->hashes[idx]) {
                    cerr << "\n[download] piece " << idx << " of " << d->file << " from " << p
                         << " failed SHA1 check, retrying from another peer" << endl;
                    bad.push_back(p);
                    continue;
                }
                if (!pwrite_full(d->fd, reply.data() + 1, reply.size() - 1, (off_t)idx * PIECE_SIZE)) {
                    lock_guard<mutex> lk(dl_mtx);
                    d->state = State::Failed;
                    d->error = "write to destination failed";
                    break;
                }
                ok = true;
                break;
            }
            if (r == Fetch::PeerError) bad.push_back(p);
            // NoPiece: a partial seeder that does not have this piece yet; no strike
        }

        bool announce_now = false, refresh_now = false;
        {
            lock_guard<mutex> lk(dl_mtx);
            for (auto &p : bad) d->strikes[p]++;
            if (ok) {
                d->pstate[idx] = 2;
                d->done++;
                d->last_progress = chrono::steady_clock::now();
                if (!d->announced) announce_now = d->announced = true;
            } else {
                d->pstate[idx] = 0;
                bool stalled = chrono::steady_clock::now() - d->last_progress > chrono::seconds(STALL_SECONDS);
                if ((++d->rounds[idx] >= MAX_ROUNDS || stalled) && d->state == State::Downloading) {
                    d->state = State::Failed;
                    d->error = stalled ? "no peer delivered a valid piece for " + to_string(STALL_SECONDS) + "s"
                                       : "piece " + to_string(idx) + " unavailable from all peers";
                } else if (!d->refreshing) {
                    refresh_now = d->refreshing = true;
                }
            }
        }

        if (ok) {
            share_mark_piece(d->group, d->file, idx);  // serve it to others right away
            if (announce_now && hooks.announce) hooks.announce(d->group, d->file);
            continue;
        }
        this_thread::sleep_for(chrono::seconds(1));
        if (refresh_now) {
            vector<string> fresh = hooks.refresh_peers ? hooks.refresh_peers(d->group, d->file)
                                                       : vector<string>();
            lock_guard<mutex> lk(dl_mtx);
            if (!fresh.empty()) {
                d->peers = fresh;
                d->strikes.clear();  // give everyone a fresh chance
            }
            d->refreshing = false;
        }
    }

    bool last;
    {
        lock_guard<mutex> lk(dl_mtx);
        last = --d->workers == 0;
    }
    if (last) finish(d);
}

}  // namespace

void dm_init(const DownloadHooks &h) { hooks = h; }

bool download_running(const string &group, const string &file) {
    lock_guard<mutex> lk(dl_mtx);
    auto it = downloads.find(group + "/" + file);
    return it != downloads.end() && it->second->state == State::Downloading;
}

string start_download(const string &group, const string &file, const string &dest, long long size,
                      const vector<string> &piece_hashes, const string &file_hash,
                      const vector<string> &peers) {
    long long expected = (size + PIECE_SIZE - 1) / PIECE_SIZE;
    if (size < 0 || (long long)piece_hashes.size() != expected) return "ERROR: Inconsistent file metadata";
    if (download_running(group, file)) return "ERROR: " + file + " is already being downloaded";
    if (size > 0 && peers.empty()) return "ERROR: No online peer is sharing " + file;

    int fd = open(dest.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return "ERROR: Cannot create " + dest + ": " + strerror(errno);
    if (ftruncate(fd, (off_t)size) < 0) {  // reserve the final size (sparse)
        string e = strerror(errno);
        close(fd);
        return "ERROR: Cannot size " + dest + ": " + e;
    }

    auto d = make_shared<Download>();
    d->group = group;
    d->file = file;
    d->dest = dest;
    d->size = size;
    d->file_hash = file_hash;
    d->hashes = piece_hashes;
    d->pieces = (int)piece_hashes.size();
    d->fd = fd;
    d->peers = peers;
    d->pstate.assign((size_t)d->pieces, 0);
    d->rounds.assign((size_t)d->pieces, 0);
    d->started = d->last_progress = chrono::steady_clock::now();
    int nworkers = max(1, min(MAX_WORKERS, d->pieces));  // >= 1 so empty files finish too
    d->workers = nworkers;

    {
        lock_guard<mutex> lk(dl_mtx);
        downloads[group + "/" + file] = d;
    }
    share_add(group, file, dest, size, false);
    for (int i = 0; i < nworkers; ++i) thread(worker, d).detach();

    return "Downloading " + file + " (" + to_string(size) + " bytes, " + to_string(d->pieces) +
           " pieces) from " + to_string(peers.size()) + " peer(s) into " + dest;
}

void show_downloads() {
    lock_guard<mutex> lk(dl_mtx);
    if (downloads.empty()) {
        cout << "No downloads" << endl;
        return;
    }
    for (auto &kv : downloads) {
        const Download &d = *kv.second;
        switch (d.state) {
        case State::Downloading:
            cout << "[D] [" << d.group << "] " << d.file << "  " << d.done << "/" << d.pieces
                 << " pieces (" << (d.pieces ? 100 * d.done / d.pieces : 0) << "%)" << endl;
            break;
        case State::Completed:
            cout << "[C] [" << d.group << "] " << d.file << endl;
            break;
        case State::Failed:
            cout << "[F] [" << d.group << "] " << d.file << "  (" << d.error << ")" << endl;
            break;
        }
    }
}
