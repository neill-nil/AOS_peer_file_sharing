/*
 * Client: command line + tracker connection.
 *
 * All tracker traffic goes through tracker_request(), which serialises access
 * to the single tracker socket with a mutex (the CLI, the heartbeat thread and
 * download workers all use it). If the tracker stops answering, the client
 * fails over to the next tracker in tracker_info.txt, logs in again with the
 * remembered credentials, and retries the request.
 */
#include "download_manager.hpp"
#include "hash_utils.hpp"
#include "net.hpp"
#include "peer.hpp"

#include <atomic>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std;

namespace {

vector<pair<string, int>> trackers;
string my_addr;  // "ip:port" of our peer server, sent to the tracker at login

mutex tmtx;      // guards everything below
int tsock = -1;
int active = -1;  // index into trackers
string cur_user, cur_pass;

vector<pair<string, int>> load_trackers(const string &path) {
    vector<pair<string, int>> out;
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        perror(("open " + path).c_str());
        exit(1);
    }
    string data;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) data.append(buf, (size_t)n);
    close(fd);
    istringstream in(data);
    for (string line; getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        string ip;
        int port;
        if (!line.empty() && parse_hostport(line, ip, port)) out.push_back({ip, port});
    }
    return out;
}

bool is_error(const string &r) { return r.rfind("ERROR", 0) == 0; }

// tmtx held
bool raw_request(const string &cmd, string &reply) {
    return tsock >= 0 && send_msg(tsock, cmd) && recv_msg(tsock, reply);
}

// tmtx held. Connect to the next reachable tracker and restore the login.
bool failover() {
    if (tsock >= 0) close(tsock);
    tsock = -1;
    int n = (int)trackers.size();
    for (int k = 1; k <= n; ++k) {
        int i = ((active + k) % n + n) % n;
        int fd = connect_to(trackers[i].first, trackers[i].second, 2000);
        if (fd < 0) continue;
        set_timeouts(fd, 10);  // a hung tracker counts as a dead one
        tsock = fd;
        bool switched = active != -1 && active != i;
        active = i;
        if (switched)
            cout << "\n[client] switched to tracker " << i + 1 << " (" << trackers[i].first << ":"
                 << trackers[i].second << ")" << endl;
        if (!cur_user.empty()) {
            string r;
            if (!raw_request("login " + cur_user + " " + cur_pass + " " + my_addr, r)) {
                close(tsock);
                tsock = -1;
                continue;
            }
            if (is_error(r)) {
                cout << "[client] automatic re-login failed: " << r << endl;
                cur_user.clear();
                cur_pass.clear();
            }
        }
        return true;
    }
    return false;
}

string tracker_request(const string &cmd) {
    lock_guard<mutex> lk(tmtx);
    for (size_t attempt = 0; attempt <= trackers.size(); ++attempt) {
        if (tsock < 0 && !failover()) break;
        string reply;
        if (raw_request(cmd, reply)) return reply;
        cout << "\n[client] lost connection to tracker " << active + 1 << ", failing over..." << endl;
        close(tsock);
        tsock = -1;
    }
    return "ERROR: No tracker reachable";
}

struct FileMeta {
    long long size = 0;
    string hash;
    vector<string> pieces, peers;
};

// "OK <size> <sha1> <n> <piece sha1>... PEERS <ip:port>..."
bool parse_file_info(const string &r, FileMeta &m) {
    istringstream in(r);
    string ok, tag;
    long long n = -1;
    in >> ok >> m.size >> m.hash >> n;
    if (ok != "OK" || !in || n < 0) return false;
    for (long long i = 0; i < n; ++i) {
        string h;
        if (!(in >> h)) return false;
        m.pieces.push_back(h);
    }
    if (!(in >> tag) || tag != "PEERS") return false;
    for (string p; in >> p;)
        if (p != my_addr) m.peers.push_back(p);
    return true;
}

string base_name(const string &p) {
    size_t s = p.find_last_of('/');
    return s == string::npos ? p : p.substr(s + 1);
}

void do_upload(const vector<string> &a) {
    if (a.size() != 3) {
        cout << "Usage: upload_file <group_id> <file_path>" << endl;
        return;
    }
    struct stat st{};
    if (stat(a[2].c_str(), &st) < 0 || !S_ISREG(st.st_mode)) {
        cout << "ERROR: " << a[2] << " is not a readable regular file" << endl;
        return;
    }
    char abs[PATH_MAX];
    if (!realpath(a[2].c_str(), abs)) {
        cout << "ERROR: cannot resolve " << a[2] << endl;
        return;
    }
    string name = base_name(abs);
    if (share_exists(a[1], name)) {
        cout << "ERROR: you already share a file named " << name << " in " << a[1] << endl;
        return;
    }

    cout << "Hashing " << name << " ..." << flush;
    long long size = 0;
    vector<string> hashes;
    string fhash;
    if (!hash_file(abs, size, hashes, fhash)) {
        cout << "\nERROR: failed to read " << a[2] << endl;
        return;
    }
    cout << " done (" << hashes.size() << " pieces)" << endl;

    ostringstream cmd;
    cmd << "upload_file " << a[1] << " " << name << " " << size << " " << fhash << " " << hashes.size();
    for (auto &h : hashes) cmd << " " << h;
    string reply = tracker_request(cmd.str());
    cout << reply << endl;
    if (!is_error(reply)) share_add(a[1], name, abs, size, true);
}

void do_download(const vector<string> &a) {
    if (a.size() != 4) {
        cout << "Usage: download_file <group_id> <file_name> <destination_path>" << endl;
        return;
    }
    const string &g = a[1], &f = a[2];
    if (download_running(g, f)) {
        cout << "ERROR: " << f << " is already being downloaded" << endl;
        return;
    }
    if (share_exists(g, f)) {
        cout << "ERROR: you already have " << f << " from " << g << endl;
        return;
    }
    string reply = tracker_request("get_file_info " + g + " " + f);
    if (is_error(reply)) {
        cout << reply << endl;
        return;
    }
    FileMeta m;
    if (!parse_file_info(reply, m)) {
        cout << "ERROR: malformed reply from tracker" << endl;
        return;
    }
    // destination may be a directory (file keeps its name) or a full file path
    string dest = a[3];
    struct stat st{};
    if (stat(dest.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) dest += "/" + f;
    cout << start_download(g, f, dest, m.size, m.pieces, m.hash, m.peers) << endl;
}

void print_help() {
    cout << "Commands:\n"
            "  create_user <user_id> <password>      login <user_id> <password>\n"
            "  create_group <group_id>               join_group <group_id>\n"
            "  leave_group <group_id>                list_groups\n"
            "  list_requests <group_id>              accept_request <group_id> <user_id>\n"
            "  upload_file <group_id> <file_path>    list_files <group_id>\n"
            "  download_file <group_id> <file_name> <destination_path>\n"
            "  show_downloads                        stop_share <group_id> <file_name>\n"
            "  logout                                quit\n";
}

}  // namespace

int main(int argc, char *argv[]) {
    if (argc != 3) {
        cerr << "Usage: " << argv[0] << " <IP>:<PORT> <tracker_info_file>\n";
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    string ip;
    int port;
    if (!parse_hostport(argv[1], ip, port)) {
        cerr << "Invalid <IP>:<PORT>: " << argv[1] << endl;
        return 1;
    }
    my_addr = argv[1];
    trackers = load_trackers(argv[2]);
    if (trackers.empty()) {
        cerr << "No trackers listed in " << argv[2] << endl;
        return 1;
    }
    if (!start_peer_server(ip, port)) return 1;

    {
        lock_guard<mutex> lk(tmtx);
        if (!failover()) {
            cerr << "Could not reach any tracker" << endl;
            return 1;
        }
        cout << "Connected to tracker " << active + 1 << " (" << trackers[active].first << ":"
             << trackers[active].second << "). Serving peers on " << my_addr << ". Type 'help'." << endl;
    }

    DownloadHooks hooks;
    hooks.refresh_peers = [](const string &g, const string &f) {
        FileMeta m;
        if (!parse_file_info(tracker_request("get_file_info " + g + " " + f), m)) return vector<string>();
        return m.peers;
    };
    hooks.announce = [](const string &g, const string &f) {
        string r = tracker_request("announce_seeder " + g + " " + f);
        if (is_error(r)) cout << "\n[client] could not register as seeder: " << r << endl;
    };
    hooks.withdraw = [](const string &g, const string &f) { tracker_request("stop_share " + g + " " + f); };
    dm_init(hooks);

    // Heartbeat: notices a dead tracker even while the user is idle, so the
    // session moves to the other tracker and our files stay reachable.
    thread([] {
        bool reachable = true;
        while (true) {
            this_thread::sleep_for(chrono::seconds(3));
            bool ok = !is_error(tracker_request("ping"));
            if (ok != reachable) cout << (ok ? "\n[client] tracker reachable again" : "\n[client] no tracker reachable") << endl;
            reachable = ok;
        }
    }).detach();

    string line;
    while (true) {
        cout << "> " << flush;
        if (!getline(cin, line)) break;
        vector<string> a;
        istringstream in(line);
        for (string t; in >> t;) a.push_back(t);
        if (a.empty()) continue;
        const string &c = a[0];

        if (c == "quit" || c == "exit") break;
        if (c == "help") {
            print_help();
        } else if (c == "login") {
            if (a.size() != 3) {
                cout << "Usage: login <user_id> <password>" << endl;
                continue;
            }
            string r = tracker_request("login " + a[1] + " " + a[2] + " " + my_addr);
            if (!is_error(r)) {
                lock_guard<mutex> lk(tmtx);
                cur_user = a[1];
                cur_pass = a[2];
            }
            cout << r << endl;
        } else if (c == "logout") {
            string r = tracker_request("logout");
            if (!is_error(r)) {
                lock_guard<mutex> lk(tmtx);
                cur_user.clear();
                cur_pass.clear();
            }
            cout << r << endl;
        } else if (c == "upload_file") {
            do_upload(a);
        } else if (c == "download_file") {
            do_download(a);
        } else if (c == "show_downloads") {
            show_downloads();
        } else if (c == "stop_share") {
            string r = tracker_request(line);
            if (!is_error(r) && a.size() == 3) share_remove(a[1], a[2]);
            cout << r << endl;
        } else if (c == "leave_group") {
            string r = tracker_request(line);
            if (!is_error(r) && a.size() == 2) share_remove_group(a[1]);
            cout << r << endl;
        } else {
            cout << tracker_request(line) << endl;  // tracker validates the rest
        }
    }

    {
        lock_guard<mutex> lk(tmtx);
        if (tsock >= 0) close(tsock);  // tracker treats the disconnect as logout
    }
    cout << flush;
    // _exit: skip static destructors while detached worker threads may still run
    _exit(0);
}
