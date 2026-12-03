#include "state.hpp"
#include "sync.hpp"

#include <sstream>

using namespace std;

mutex state_mtx;
map<string, string> users;
map<string, string> online;
map<string, uint64_t> local_sessions;
map<string, Group> groups;

static void op_leave(const string &gid, const string &user) {
    auto it = groups.find(gid);
    if (it == groups.end()) return;
    Group &g = it->second;
    g.members.erase(user);
    g.requests.erase(user);

    // a user who leaves a group stops sharing its files there
    for (auto f = g.files.begin(); f != g.files.end();) {
        f->second.sharers.erase(user);
        if (f->second.sharers.empty()) f = g.files.erase(f);
        else ++f;
    }

    if (g.owner == user) {
        if (g.members.empty()) groups.erase(it);       // last member gone
        else g.owner = *g.members.begin();             // deterministic hand-over
    }
}

void apply_op(const string &op) {
    istringstream in(op);
    string cmd;
    in >> cmd;

    if (cmd == "CREATE_USER") {
        string u, p;
        in >> u >> p;
        if (!u.empty() && !users.count(u)) users[u] = p;
    } else if (cmd == "LOGIN") {
        string u, addr;
        in >> u >> addr;
        if (users.count(u)) online[u] = addr;
    } else if (cmd == "LOGOUT") {
        string u;
        in >> u;
        online.erase(u);
    } else if (cmd == "CREATE_GROUP") {
        string gid, owner;
        in >> gid >> owner;
        if (!gid.empty() && !groups.count(gid)) {
            Group &g = groups[gid];
            g.owner = owner;
            g.members.insert(owner);
        }
    } else if (cmd == "JOIN_REQ") {
        string gid, u;
        in >> gid >> u;
        auto it = groups.find(gid);
        if (it != groups.end() && !it->second.members.count(u)) it->second.requests.insert(u);
    } else if (cmd == "ACCEPT") {
        string gid, u;
        in >> gid >> u;
        auto it = groups.find(gid);
        if (it != groups.end()) {
            it->second.requests.erase(u);
            it->second.members.insert(u);
        }
    } else if (cmd == "LEAVE") {
        string gid, u;
        in >> gid >> u;
        op_leave(gid, u);
    } else if (cmd == "UPLOAD") {
        string gid, fname, u, fhash;
        long long size = -1;
        long long n = -1;
        in >> gid >> fname >> u >> size >> fhash >> n;
        if (!in || n < 0) return;
        vector<string> hashes;
        hashes.reserve((size_t)n);
        for (long long i = 0; i < n; ++i) {
            string h;
            if (!(in >> h)) return;
            hashes.push_back(h);
        }
        auto it = groups.find(gid);
        if (it == groups.end()) return;
        auto f = it->second.files.find(fname);
        if (f == it->second.files.end()) {
            FileInfo &fi = it->second.files[fname];
            fi.size = size;
            fi.file_hash = fhash;
            fi.piece_hashes = std::move(hashes);
            fi.sharers.insert(u);
        } else if (f->second.file_hash == fhash) {
            f->second.sharers.insert(u);  // same content uploaded again: one more sharer
        }
    } else if (cmd == "SEED") {
        string gid, fname, u;
        in >> gid >> fname >> u;
        auto it = groups.find(gid);
        if (it == groups.end()) return;
        auto f = it->second.files.find(fname);
        if (f != it->second.files.end()) f->second.sharers.insert(u);
    } else if (cmd == "STOP_SHARE") {
        string gid, fname, u;
        in >> gid >> fname >> u;
        auto it = groups.find(gid);
        if (it == groups.end()) return;
        auto f = it->second.files.find(fname);
        if (f == it->second.files.end()) return;
        f->second.sharers.erase(u);
        if (f->second.sharers.empty()) it->second.files.erase(f);
    }
    // NOP and unknown ops are ignored
}

void commit(const string &op) {
    apply_op(op);
    sync_broadcast(op);
}

vector<string> snapshot_ops() {
    vector<string> ops;
    for (auto &u : users) ops.push_back("CREATE_USER " + u.first + " " + u.second);
    for (auto &gp : groups) {
        const string &gid = gp.first;
        const Group &g = gp.second;
        ops.push_back("CREATE_GROUP " + gid + " " + g.owner);
        for (auto &m : g.members) ops.push_back("ACCEPT " + gid + " " + m);
        for (auto &r : g.requests) ops.push_back("JOIN_REQ " + gid + " " + r);
        for (auto &fp : g.files) {
            const FileInfo &f = fp.second;
            bool first = true;
            for (auto &s : f.sharers) {
                if (first) {
                    ostringstream o;
                    o << "UPLOAD " << gid << " " << fp.first << " " << s << " " << f.size << " "
                      << f.file_hash << " " << f.piece_hashes.size();
                    for (auto &h : f.piece_hashes) o << " " << h;
                    ops.push_back(o.str());
                    first = false;
                } else {
                    ops.push_back("SEED " + gid + " " + fp.first + " " + s);
                }
            }
        }
    }
    // Only sessions held by THIS tracker are authoritative; logins learned
    // from the other tracker are that tracker's business.
    for (auto &s : local_sessions) {
        auto it = online.find(s.first);
        if (it != online.end()) ops.push_back("LOGIN " + s.first + " " + it->second);
    }
    return ops;
}
