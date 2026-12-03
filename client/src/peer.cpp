#include "peer.hpp"
#include "hash_utils.hpp"
#include "net.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sstream>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std;

namespace {

struct SharedFile {
    string path;
    long long size = 0;
    vector<bool> have;  // per-piece availability
};

mutex reg_mtx;
map<string, SharedFile> registry;  // key: group + '/' + file

string key_of(const string &g, const string &f) { return g + "/" + f; }

int pieces_for(long long size) { return (int)((size + PIECE_SIZE - 1) / PIECE_SIZE); }

string serve_piece(const string &group, const string &file, long long idx) {
    string path;
    long long size = 0;
    {
        lock_guard<mutex> lk(reg_mtx);
        auto it = registry.find(key_of(group, file));
        if (it == registry.end()) return "Enot shared";
        if (idx < 0 || idx >= (long long)it->second.have.size()) return "Ebad piece index";
        if (!it->second.have[(size_t)idx]) return "Epiece not available yet";
        path = it->second.path;
        size = it->second.size;
    }
    long long off = idx * PIECE_SIZE;
    size_t len = (size_t)min(PIECE_SIZE, size - off);

    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return "Ecannot open file";
    string reply(1 + len, '\0');
    reply[0] = 'O';
    size_t got = 0;
    while (got < len) {
        ssize_t n = pread(fd, &reply[1 + got], len - got, (off_t)(off + (long long)got));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got != len) return "Eread error";
    return reply;
}

void handle_peer(int fd) {
    set_timeouts(fd, 30);  // drop idle/hung downloaders
    string req;
    while (recv_msg(fd, req)) {
        istringstream in(req);
        string cmd, group, file;
        long long idx = -1;
        in >> cmd >> group >> file >> idx;
        string reply = (cmd == "GET_PIECE" && in) ? serve_piece(group, file, idx) : "Ebad request";
        if (!send_msg(fd, reply)) break;
    }
    close(fd);
}

}  // namespace

void share_add(const string &group, const string &file, const string &path, long long size, bool complete) {
    SharedFile sf;
    sf.path = path;
    sf.size = size;
    sf.have.assign((size_t)pieces_for(size), complete);
    lock_guard<mutex> lk(reg_mtx);
    registry[key_of(group, file)] = std::move(sf);
}

void share_mark_piece(const string &group, const string &file, int piece) {
    lock_guard<mutex> lk(reg_mtx);
    auto it = registry.find(key_of(group, file));
    if (it != registry.end() && piece >= 0 && piece < (int)it->second.have.size())
        it->second.have[(size_t)piece] = true;
}

void share_remove(const string &group, const string &file) {
    lock_guard<mutex> lk(reg_mtx);
    registry.erase(key_of(group, file));
}

void share_remove_group(const string &group) {
    lock_guard<mutex> lk(reg_mtx);
    string prefix = group + "/";
    for (auto it = registry.begin(); it != registry.end();) {
        if (it->first.compare(0, prefix.size(), prefix) == 0) it = registry.erase(it);
        else ++it;
    }
}

bool share_exists(const string &group, const string &file) {
    lock_guard<mutex> lk(reg_mtx);
    return registry.count(key_of(group, file)) > 0;
}

bool start_peer_server(const string &ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return false;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid client IP %s\n", ip.c_str());
        close(fd);
        return false;
    }
    if (bind(fd, (sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 64) < 0) {
        perror("peer server bind/listen");
        close(fd);
        return false;
    }
    thread([fd] {
        while (true) {
            int c = accept(fd, nullptr, nullptr);
            if (c < 0) {
                if (errno == EINTR || errno == ECONNABORTED) continue;
                if (errno == EMFILE || errno == ENFILE) {  // out of fds: back off
                    usleep(100000);
                    continue;
                }
                break;
            }
            thread(handle_peer, c).detach();
        }
        close(fd);
    }).detach();
    return true;
}
