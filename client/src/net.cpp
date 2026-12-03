#include "net.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

using namespace std;

bool send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        // MSG_NOSIGNAL: a dead peer must give us EPIPE, not kill us with SIGPIPE
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += (size_t)n;
    }
    return true;
}

bool recv_all(int fd, char *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;  // orderly shutdown by peer
        got += (size_t)n;
    }
    return true;
}

bool send_msg(int fd, const string &payload) {
    if (payload.size() > MAX_MSG_SIZE) return false;
    // header and body in one buffer -> one send() in the common case, which
    // avoids Nagle/delayed-ACK stalls between a tiny header and its body
    string frame(4 + payload.size(), '\0');
    uint32_t len = htonl((uint32_t)payload.size());
    memcpy(&frame[0], &len, 4);
    if (!payload.empty()) memcpy(&frame[4], payload.data(), payload.size());
    return send_all(fd, frame.data(), frame.size());
}

bool recv_msg(int fd, string &payload) {
    uint32_t len_be = 0;
    if (!recv_all(fd, (char *)&len_be, 4)) return false;
    uint32_t len = ntohl(len_be);
    if (len > MAX_MSG_SIZE) return false;  // corrupt / hostile frame
    payload.assign(len, '\0');
    if (len == 0) return true;
    return recv_all(fd, &payload[0], len);
}

int connect_to(const string &ip, int port, int timeout_ms) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (rc < 0) {
        pollfd p{fd, POLLOUT, 0};
        rc = poll(&p, 1, timeout_ms);
        int err = 0;
        socklen_t el = sizeof(err);
        if (rc <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err != 0) {
            close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    return fd;
}

void set_timeouts(int fd, int seconds) {
    timeval tv{};
    tv.tv_sec = seconds;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

bool parse_hostport(const string &s, string &ip, int &port) {
    size_t c = s.rfind(':');
    if (c == string::npos || c == 0 || c + 1 >= s.size()) return false;
    ip = s.substr(0, c);
    port = 0;
    for (size_t i = c + 1; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        port = port * 10 + (s[i] - '0');
        if (port > 65535) return false;
    }
    return port > 0;
}
