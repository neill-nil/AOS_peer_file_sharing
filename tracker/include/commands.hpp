#pragma once
#include <cstdint>
#include <string>
#include <vector>

// One connected client.
struct Session {
    uint64_t id = 0;
    std::string user;   // empty while not logged in
};

using Args = std::vector<std::string>;

/*
 * Every handler runs with state_mtx held (taken in handle_command), so it can
 * read/modify state freely. Replies are human readable text; a failed command
 * always starts with "ERROR".
 */

// user.cpp: users and groups
std::string cmd_create_user(Session &s, const Args &a);
std::string cmd_login(Session &s, const Args &a);
std::string cmd_logout(Session &s, const Args &a);
std::string cmd_create_group(Session &s, const Args &a);
std::string cmd_join_group(Session &s, const Args &a);
std::string cmd_leave_group(Session &s, const Args &a);
std::string cmd_list_groups(Session &s, const Args &a);
std::string cmd_list_requests(Session &s, const Args &a);
std::string cmd_accept_request(Session &s, const Args &a);

// file.cpp: file metadata
std::string cmd_upload_file(Session &s, const Args &a);
std::string cmd_list_files(Session &s, const Args &a);
std::string cmd_get_file_info(Session &s, const Args &a);
std::string cmd_announce_seeder(Session &s, const Args &a);
std::string cmd_stop_share(Session &s, const Args &a);

// shared helpers (user.cpp)
bool logged_in(const Session &s);
bool is_member(const std::string &gid, const std::string &user);
bool valid_name(const std::string &s);

std::string handle_command(Session &s, const std::string &line);
void end_session(Session &s);   // client disconnected: auto-logout
