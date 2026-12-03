#include "commands.hpp"
#include "state.hpp"

using namespace std;

static const string NEED_LOGIN = "ERROR: You must be logged in";

bool logged_in(const Session &s) { return !s.user.empty(); }

bool is_member(const string &gid, const string &user) {
    auto it = groups.find(gid);
    return it != groups.end() && it->second.members.count(user);
}

// Names travel inside space-separated ops, so they must be single tokens.
bool valid_name(const string &s) {
    if (s.empty() || s.size() > 255) return false;
    for (unsigned char c : s)
        if (c <= ' ' || c == 0x7f) return false;
    return true;
}

string cmd_create_user(Session &, const Args &a) {
    if (a.size() != 3) return "ERROR: Usage: create_user <user_id> <password>";
    if (!valid_name(a[1]) || !valid_name(a[2])) return "ERROR: Invalid user id or password";
    if (users.count(a[1])) return "ERROR: User already exists";
    commit("CREATE_USER " + a[1] + " " + a[2]);
    return "User " + a[1] + " created";
}

// login <user> <password> <peer ip:port>   (the client appends its address)
string cmd_login(Session &s, const Args &a) {
    if (a.size() != 4) return "ERROR: Usage: login <user_id> <password>";
    const string &u = a[1];
    const string &addr = a[3];
    if (logged_in(s)) return "ERROR: Already logged in as " + s.user + " (logout first)";
    auto it = users.find(u);
    if (it == users.end() || it->second != a[2]) return "ERROR: Invalid credentials";

    auto on = online.find(u);
    if (on != online.end() && on->second != addr)
        return "ERROR: User already logged in from another client";
    // Same address -> the same client re-connecting (tracker failover); let it resume.

    commit("LOGIN " + u + " " + addr);
    local_sessions[u] = s.id;
    s.user = u;
    return "Login successful. Welcome " + u;
}

string cmd_logout(Session &s, const Args &) {
    if (!logged_in(s)) return "ERROR: Not logged in";
    string u = s.user;
    commit("LOGOUT " + u);
    local_sessions.erase(u);
    s.user.clear();
    return "Logged out " + u + " (your files are no longer shared until next login)";
}

void end_session(Session &s) {
    if (!logged_in(s)) return;
    auto it = local_sessions.find(s.user);
    // Only log out if this connection still owns the session; a newer
    // connection of the same client may already have taken over.
    if (it != local_sessions.end() && it->second == s.id) {
        local_sessions.erase(it);
        commit("LOGOUT " + s.user);
    }
    s.user.clear();
}

string cmd_create_group(Session &s, const Args &a) {
    if (a.size() != 2) return "ERROR: Usage: create_group <group_id>";
    if (!logged_in(s)) return NEED_LOGIN;
    if (!valid_name(a[1])) return "ERROR: Invalid group id";
    if (groups.count(a[1])) return "ERROR: Group already exists";
    commit("CREATE_GROUP " + a[1] + " " + s.user);
    return "Group " + a[1] + " created (you are the owner)";
}

string cmd_join_group(Session &s, const Args &a) {
    if (a.size() != 2) return "ERROR: Usage: join_group <group_id>";
    if (!logged_in(s)) return NEED_LOGIN;
    auto it = groups.find(a[1]);
    if (it == groups.end()) return "ERROR: Group does not exist";
    if (it->second.members.count(s.user)) return "ERROR: Already a member of " + a[1];
    if (it->second.requests.count(s.user)) return "ERROR: Join request already pending";
    commit("JOIN_REQ " + a[1] + " " + s.user);
    return "Join request sent to owner of " + a[1];
}

string cmd_leave_group(Session &s, const Args &a) {
    if (a.size() != 2) return "ERROR: Usage: leave_group <group_id>";
    if (!logged_in(s)) return NEED_LOGIN;
    auto it = groups.find(a[1]);
    if (it == groups.end()) return "ERROR: Group does not exist";
    if (!it->second.members.count(s.user)) {
        if (it->second.requests.count(s.user)) {
            commit("LEAVE " + a[1] + " " + s.user);  // withdraws the pending request
            return "Join request for " + a[1] + " withdrawn";
        }
        return "ERROR: Not a member of " + a[1];
    }
    bool was_owner = it->second.owner == s.user;
    commit("LEAVE " + a[1] + " " + s.user);

    auto g = groups.find(a[1]);
    if (g == groups.end()) return "Left " + a[1] + "; group deleted (no members left)";
    if (was_owner) return "Left " + a[1] + "; new owner is " + g->second.owner;
    return "Left group " + a[1];
}

string cmd_list_groups(Session &s, const Args &) {
    if (!logged_in(s)) return NEED_LOGIN;
    if (groups.empty()) return "No groups";
    string r = "Groups:";
    for (auto &g : groups)
        r += "\n  " + g.first + " (owner: " + g.second.owner + ", members: " +
             to_string(g.second.members.size()) + ")";
    return r;
}

string cmd_list_requests(Session &s, const Args &a) {
    if (a.size() != 2) return "ERROR: Usage: list_requests <group_id>";
    if (!logged_in(s)) return NEED_LOGIN;
    auto it = groups.find(a[1]);
    if (it == groups.end()) return "ERROR: Group does not exist";
    if (it->second.owner != s.user) return "ERROR: Only the group owner can view requests";
    if (it->second.requests.empty()) return "No pending requests for " + a[1];
    string r = "Pending requests for " + a[1] + ":";
    for (auto &u : it->second.requests) r += "\n  " + u;
    return r;
}

string cmd_accept_request(Session &s, const Args &a) {
    if (a.size() != 3) return "ERROR: Usage: accept_request <group_id> <user_id>";
    if (!logged_in(s)) return NEED_LOGIN;
    auto it = groups.find(a[1]);
    if (it == groups.end()) return "ERROR: Group does not exist";
    if (it->second.owner != s.user) return "ERROR: Only the group owner can accept requests";
    if (!it->second.requests.count(a[2])) return "ERROR: No pending request from " + a[2];
    commit("ACCEPT " + a[1] + " " + a[2]);
    return a[2] + " added to " + a[1];
}
