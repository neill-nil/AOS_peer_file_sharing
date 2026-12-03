#include "sync.hpp"
#include "net.hpp"
#include "state.hpp"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <memory>
#include <sstream>
#include <thread>
#include <unistd.h>

using namespace std;

namespace {

struct PeerLink {
    int tracker_no = 0;
    string ip;
    int port = 0;
    bool connected = false;   // ops are only queued while connected
    bool reset = false;       // request: drop and re-establish (resend snapshot)
    deque<string> queue;
    string last_instance;     // instance id last seen on an inbound link from this peer
};

mutex q_mtx;                  // guards every PeerLink field
condition_variable q_cv;
vector<unique_ptr<PeerLink>> links;
int self_no = 0;
string self_instance;

void sender_loop(PeerLink *link) {
    while (true) {
        int fd = connect_to(link->ip, link->port, 1000);
        if (fd < 0) {
            this_thread::sleep_for(chrono::seconds(1));
            continue;
        }
        set_timeouts(fd, 5);

        bool ok = send_msg(fd, "TRACKER_SYNC " + to_string(self_no) + " " + self_instance);

        // Take the snapshot and start queueing atomically (lock order:
        // state_mtx -> q_mtx, same as commit()), so no op is lost or doubled.
        vector<string> snap;
        if (ok) {
            lock_guard<mutex> sl(state_mtx);
            snap = snapshot_ops();
            lock_guard<mutex> ql(q_mtx);
            link->queue.clear();
            link->connected = true;
            link->reset = false;
        }
        for (size_t i = 0; ok && i < snap.size(); ++i) ok = send_msg(fd, snap[i]);
        if (ok)
            cout << "[sync] linked to tracker " << link->tracker_no << " (sent " << snap.size()
                 << " ops)" << endl;

        while (ok) {
            string op;
            {
                unique_lock<mutex> ql(q_mtx);
                q_cv.wait_for(ql, chrono::seconds(2),
                              [&] { return !link->queue.empty() || link->reset; });
                if (link->reset) break;
                if (link->queue.empty()) {
                    op = "NOP";  // heartbeat
                } else {
                    op = std::move(link->queue.front());
                    link->queue.pop_front();
                }
            }
            ok = send_msg(fd, op);
        }

        {
            lock_guard<mutex> ql(q_mtx);
            link->connected = false;
            link->queue.clear();
        }
        close(fd);
        if (!ok) cout << "[sync] lost link to tracker " << link->tracker_no << endl;
        this_thread::sleep_for(chrono::milliseconds(500));
    }
}

}  // namespace

void start_sync(int my_no, const vector<pair<string, int>> &peers) {
    self_no = my_no;
    self_instance = to_string(getpid()) + "-" +
                    to_string(chrono::steady_clock::now().time_since_epoch().count());
    int no = 1;
    for (auto &p : peers) {
        if (no == my_no) ++no;  // peers excludes ourselves; keep numbering
        auto link = make_unique<PeerLink>();
        link->tracker_no = no++;
        link->ip = p.first;
        link->port = p.second;
        links.push_back(std::move(link));
    }
    for (auto &l : links) thread(sender_loop, l.get()).detach();
}

void sync_broadcast(const string &op) {
    lock_guard<mutex> ql(q_mtx);
    for (auto &l : links)
        if (l->connected) l->queue.push_back(op);
    q_cv.notify_all();
}

void handle_sync_connection(int fd, const string &hello) {
    istringstream in(hello);
    string tag, instance;
    int peer_no = 0;
    in >> tag >> peer_no >> instance;

    {
        lock_guard<mutex> ql(q_mtx);
        for (auto &l : links) {
            if (l->tracker_no != peer_no) continue;
            // A different instance id means the peer restarted with empty
            // state: push our snapshot to it right away.
            if (!l->last_instance.empty() && l->last_instance != instance) l->reset = true;
            l->last_instance = instance;
        }
        q_cv.notify_all();
    }
    cout << "[sync] receiving updates from tracker " << peer_no << endl;

    string op;
    while (recv_msg(fd, op)) {
        if (op == "NOP") continue;
        lock_guard<mutex> sl(state_mtx);
        istringstream oi(op);
        string cmd, user;
        oi >> cmd >> user;
        // The user is connected to US; a logout coming from the other tracker
        // is stale (e.g. client failed over here) and must not end the session.
        if (cmd == "LOGOUT" && local_sessions.count(user)) continue;
        apply_op(op);
    }
    cout << "[sync] tracker " << peer_no << " disconnected" << endl;
    close(fd);
}
