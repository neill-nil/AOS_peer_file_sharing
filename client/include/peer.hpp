#pragma once
#include <string>

/*
 * Local share registry + peer (seeder) server.
 *
 * The registry remembers, for every (group, file) this client can serve, the
 * local path and which pieces are present. Uploaded files have all pieces;
 * files being downloaded gain pieces as they are verified, so a client starts
 * serving pieces to others before its own download has finished.
 *
 * Peer protocol (framed with send_msg/recv_msg, several requests may be sent
 * over one connection):
 *   request : "GET_PIECE <group> <file> <piece_index>"
 *   response: 'O' followed by the raw piece bytes      (success)
 *             'E' followed by an error text            (missing / not shared)
 */
void share_add(const std::string &group, const std::string &file, const std::string &path,
               long long size, bool complete);
void share_mark_piece(const std::string &group, const std::string &file, int piece);
void share_remove(const std::string &group, const std::string &file);
void share_remove_group(const std::string &group);
bool share_exists(const std::string &group, const std::string &file);

// Bind + listen synchronously (returns false if the port is unusable), then
// serve peers on a background thread.
bool start_peer_server(const std::string &ip, int port);
