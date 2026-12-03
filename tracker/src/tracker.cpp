#include "tracker.hpp"
#include "commands.hpp"
#include "net.hpp"
#include "state.hpp"
#include "sync.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <sstream>
#include <thread>
#include <unistd.h>

using namespace std;

using Handler = string (*)(Session &, const Args &);

static const map<string, Handler> HANDLERS = {
    {"create_user", cmd_create_user},     {"login", cmd_login},
    {"logout", cmd_logout},               {"create_group", cmd_create_group},
    {"join_group", cmd_join_group},       {"leave_group", cmd_leave_group},
    {"list_groups", cmd_list_groups},     {"list_requests", cmd_list_requests},
    {"accept_request", cmd_accept_request}, {"upload_file", cmd_upload_file},
    {"list_files", cmd_list_files},       {"get_file_info", cmd_get_file_info},
    {"announce_seeder", cmd_announce_seeder}, {"stop_share", cmd_stop_share},
};

string handle_command(Session &s, const string &line) {
    Args a;
    istringstream in(line);
    for (string t; in >> t;) a.push_back(t);
    if (a.empty()) return "ERROR: Empty command";
    if (a[0] == "ping") return "PONG";  // client heartbeat, no state touched

    auto h = HANDLERS.find(a[0]);
    if (h == HANDLERS.end()) return "ERROR: Unknown command '" + a[0] + "'";
    lock_guard<mutex> lk(state_mtx);
    return h->second(s, a);
}

static atomic<uint64_t> next_session{1};

static void serve_connection(int fd) {
    string first;
    if (!recv_msg(fd, first)) {
        close(fd);
        return;
    }
    if (first.rfind("TRACKER_SYNC", 0) == 0) {
        set_timeouts(fd, 10);  // peer sends NOP every 2s; silence = dead
        handle_sync_connection(fd, first);
        return;
    }

    Session s;
    s.id = next_session++;
    string msg = std::move(first);
    do {
        string reply = handle_command(s, msg);
        if (!send_msg(fd, reply)) break;
    } while (recv_msg(fd, msg));

    if (!s.user.empty()) {
        cout << "[tracker] client of " << s.user << " disconnected, auto-logout" << endl;
        lock_guard<mutex> lk(state_mtx);
        end_session(s);
    }
    close(fd);
}

void tracker_loop(int server_fd) {
    while (true) {
        sockaddr_in addr{};
        socklen_t len = sizeof(addr);
        int fd = accept(server_fd, (sockaddr *)&addr, &len);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            if (errno == EBADF || errno == EINVAL) return;  // listener closed (quit)
            perror("accept");
            continue;
        }
        thread(serve_connection, fd).detach();
    }
}

int setup_tracker(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        exit(1);
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        exit(1);
    }
    if (listen(fd, 64) < 0) {
        perror("listen");
        exit(1);
    }
    return fd;
}
