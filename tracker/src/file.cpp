#include "commands.hpp"
#include "state.hpp"

#include <sstream>

using namespace std;

static const string NEED_LOGIN = "ERROR: You must be logged in";

static bool is_sha1_hex(const string &h) {
    if (h.size() != 40) return false;
    for (char c : h)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

static int online_seeders(const FileInfo &f) {
    int n = 0;
    for (auto &u : f.sharers) n += online.count(u) ? 1 : 0;
    return n;
}

// upload_file <group> <file_name> <size> <file_sha1> <n_pieces> <piece_sha1> ...
// (the client hashes the file locally and sends only metadata)
string cmd_upload_file(Session &s, const Args &a) {
    if (!logged_in(s)) return NEED_LOGIN;
    if (a.size() < 6) return "ERROR: Usage: upload_file <group_id> <file_path>";
    const string &gid = a[1], &fname = a[2];
    if (!groups.count(gid)) return "ERROR: Group does not exist";
    if (!is_member(gid, s.user)) return "ERROR: You are not a member of " + gid;
    if (!valid_name(fname)) return "ERROR: File names must not contain spaces";

    long long size = -1, n = -1;
    try {
        size = stoll(a[3]);
        n = stoll(a[5]);
    } catch (...) {
        return "ERROR: Malformed upload request";
    }
    long long expected = (size + PIECE_SIZE - 1) / PIECE_SIZE;
    if (size < 0 || n != expected || (long long)a.size() != 6 + n || !is_sha1_hex(a[4]))
        return "ERROR: Malformed upload request";
    for (long long i = 0; i < n; ++i)
        if (!is_sha1_hex(a[6 + i])) return "ERROR: Malformed piece hash";

    auto &files = groups[gid].files;
    auto f = files.find(fname);
    if (f != files.end()) {
        if (f->second.file_hash != a[4])
            return "ERROR: A different file named " + fname + " already exists in " + gid;
        // Same user, same content (e.g. logged in from a new client): nothing
        // changes on the tracker, the client just starts serving it again.
        if (f->second.sharers.count(s.user)) return "File " + fname + " is already shared by you in " + gid;
    }

    ostringstream op;
    op << "UPLOAD " << gid << " " << fname << " " << s.user << " " << size << " " << a[4] << " " << n;
    for (long long i = 0; i < n; ++i) op << " " << a[6 + i];
    commit(op.str());
    return "File " + fname + " shared in " + gid + " (" + to_string(n) + " pieces)";
}

string cmd_list_files(Session &s, const Args &a) {
    if (a.size() != 2) return "ERROR: Usage: list_files <group_id>";
    if (!logged_in(s)) return NEED_LOGIN;
    auto it = groups.find(a[1]);
    if (it == groups.end()) return "ERROR: Group does not exist";
    if (!it->second.members.count(s.user)) return "ERROR: You are not a member of " + a[1];
    if (it->second.files.empty()) return "No files in " + a[1];
    string r = "Files in " + a[1] + ":";
    for (auto &f : it->second.files)
        r += "\n  " + f.first + "  (" + to_string(f.second.size) + " bytes, " +
             to_string(online_seeders(f.second)) + " online seeder(s))";
    return r;
}

// Reply: OK <size> <file_sha1> <n> <piece_sha1>... PEERS <ip:port> ...
string cmd_get_file_info(Session &s, const Args &a) {
    if (a.size() != 3) return "ERROR: Usage: get_file_info <group_id> <file_name>";
    if (!logged_in(s)) return NEED_LOGIN;
    auto it = groups.find(a[1]);
    if (it == groups.end()) return "ERROR: Group does not exist";
    if (!it->second.members.count(s.user)) return "ERROR: You are not a member of " + a[1];
    auto f = it->second.files.find(a[2]);
    if (f == it->second.files.end()) return "ERROR: No such file in " + a[1];

    ostringstream o;
    o << "OK " << f->second.size << " " << f->second.file_hash << " " << f->second.piece_hashes.size();
    for (auto &h : f->second.piece_hashes) o << " " << h;
    o << " PEERS";
    for (auto &u : f->second.sharers) {
        auto on = online.find(u);
        if (on != online.end() && u != s.user) o << " " << on->second;
    }
    return o.str();
}

// A downloader that holds verified pieces of a file becomes a seeder.
string cmd_announce_seeder(Session &s, const Args &a) {
    if (a.size() != 3) return "ERROR: Usage: announce_seeder <group_id> <file_name>";
    if (!logged_in(s)) return NEED_LOGIN;
    if (!is_member(a[1], s.user)) return "ERROR: You are not a member of " + a[1];
    auto &files = groups[a[1]].files;
    if (!files.count(a[2])) return "ERROR: No such file in " + a[1];
    commit("SEED " + a[1] + " " + a[2] + " " + s.user);
    return "Now seeding " + a[2];
}

string cmd_stop_share(Session &s, const Args &a) {
    if (a.size() != 3) return "ERROR: Usage: stop_share <group_id> <file_name>";
    if (!logged_in(s)) return NEED_LOGIN;
    if (!is_member(a[1], s.user)) return "ERROR: You are not a member of " + a[1];
    auto &files = groups[a[1]].files;
    auto f = files.find(a[2]);
    if (f == files.end()) return "ERROR: No such file in " + a[1];
    if (!f->second.sharers.count(s.user)) return "ERROR: You are not sharing " + a[2];
    bool last = f->second.sharers.size() == 1;
    commit("STOP_SHARE " + a[1] + " " + a[2] + " " + s.user);
    return "Stopped sharing " + a[2] + (last ? " (no sharers left, file removed from group)" : "");
}
