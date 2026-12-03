#pragma once
#include <cstdint>
#include <string>

/*
 * Message framing used on every TCP link (client<->tracker, tracker<->tracker,
 * client<->client):
 *
 *     +----------------------------+---------------------+
 *     | length (4 bytes, big-end.) | payload (length B)  |
 *     +----------------------------+---------------------+
 *
 * TCP is a byte stream, so a single recv() may return half a message or two
 * messages glued together. The length prefix tells the receiver exactly how
 * many bytes belong to the current message; recv_all() loops until they have
 * all arrived, which is how partial transmissions are handled.
 */
static const uint32_t MAX_MSG_SIZE = 16u * 1024u * 1024u;

bool send_all(int fd, const char *buf, size_t len);
bool recv_all(int fd, char *buf, size_t len);
bool send_msg(int fd, const std::string &payload);
bool recv_msg(int fd, std::string &payload);

// Connect with a timeout so an unreachable host cannot hang the caller.
int connect_to(const std::string &ip, int port, int timeout_ms);
// Apply SO_RCVTIMEO / SO_SNDTIMEO (seconds, 0 = no timeout).
void set_timeouts(int fd, int seconds);
bool parse_hostport(const std::string &s, std::string &ip, int &port);
