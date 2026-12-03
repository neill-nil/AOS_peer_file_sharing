#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

static const long long PIECE_SIZE = 512 * 1024;

struct FileInfo {
    long long size = 0;
    std::string file_hash;                  // SHA1 of the whole file
    std::vector<std::string> piece_hashes;  // SHA1 of each 512KB piece
    // Users who share this file. A sharer stays in the set while logged out,
    // so sharing resumes automatically on the next login; only users that are
    // currently online are handed out as peers.
    std::set<std::string> sharers;
};

struct Group {
    std::string owner;
    std::set<std::string> members;   // std::set -> deterministic order, so both
    std::set<std::string> requests;  // trackers pick the same new owner
    std::map<std::string, FileInfo> files;
};

/*
 * All tracker state lives in these maps and is guarded by ONE mutex.
 * Every operation is short (map lookups), so a single lock keeps the code
 * simple and makes each command atomic with respect to sync updates.
 */
extern std::mutex state_mtx;
extern std::map<std::string, std::string> users;            // user -> password
extern std::map<std::string, std::string> online;           // user -> peer "ip:port"
extern std::map<std::string, uint64_t> local_sessions;      // user -> session id on THIS tracker
extern std::map<std::string, Group> groups;

/*
 * State changes are expressed as one-line operations ("ops"), e.g.
 *   CREATE_USER alice pw      LOGIN alice 127.0.0.1:6001   LOGOUT alice
 *   CREATE_GROUP g1 alice     JOIN_REQ g1 bob              ACCEPT g1 bob
 *   LEAVE g1 bob              UPLOAD g1 f size hash n h1..hn
 *   SEED g1 f bob             STOP_SHARE g1 f bob
 * The same apply_op() runs for local commands and for ops received from the
 * other tracker, so both trackers execute identical logic. Ops are written to
 * be idempotent so that re-applying a snapshot is harmless.
 */
void apply_op(const std::string &op);       // caller holds state_mtx
void commit(const std::string &op);         // apply locally + send to peer trackers
std::vector<std::string> snapshot_ops();    // full state as ops; caller holds state_mtx
