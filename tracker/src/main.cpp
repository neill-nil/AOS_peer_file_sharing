#include "net.hpp"
#include "sync.hpp"
#include "tracker.hpp"

#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std;

// Read "ip:port" lines from the tracker info file (blank lines ignored).
static vector<pair<string, int>> load_trackers(const string &path) {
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

    size_t pos = 0;
    while (pos <= data.size()) {
        size_t nl = data.find('\n', pos);
        if (nl == string::npos) nl = data.size();
        string line = data.substr(pos, nl - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) {
            string ip;
            int port;
            if (!parse_hostport(line, ip, port)) {
                cerr << "Invalid line in " << path << ": " << line << endl;
                exit(1);
            }
            out.push_back({ip, port});
        }
        pos = nl + 1;
    }
    return out;
}

int main(int argc, char *argv[]) {
    if (argc != 3) {
        cerr << "Usage: " << argv[0] << " <tracker_info_file> <tracker_no>\n";
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    auto trackers = load_trackers(argv[1]);
    int no = atoi(argv[2]);
    if (no < 1 || no > (int)trackers.size()) {
        cerr << "tracker_no must be between 1 and " << trackers.size() << endl;
        return 1;
    }

    vector<pair<string, int>> peers;
    for (int i = 0; i < (int)trackers.size(); ++i)
        if (i != no - 1) peers.push_back(trackers[i]);

    int server_fd = setup_tracker(trackers[no - 1].second);
    cout << "Tracker " << no << " listening on " << trackers[no - 1].first << ":"
         << trackers[no - 1].second << "  (type 'quit' to stop)" << endl;

    start_sync(no, peers);
    thread(tracker_loop, server_fd).detach();

    string line;
    while (getline(cin, line)) {
        if (line == "quit") {
            cout << "Shutting down tracker " << no << endl;
            shutdown(server_fd, SHUT_RDWR);
            close(server_fd);
            cout << flush;
            // _exit: the kernel closes every client/sync socket. Running static
            // destructors here would race with the detached worker threads.
            _exit(0);
        }
        if (!line.empty()) cout << "Unknown console command (only 'quit')" << endl;
    }
    // stdin closed (e.g. started in background): keep serving until killed
    while (true) pause();
}
