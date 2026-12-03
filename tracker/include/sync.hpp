#pragma once
#include <string>
#include <utility>
#include <vector>

/*
 * Tracker <-> tracker synchronisation over TCP.
 *
 * Each tracker keeps one OUTGOING link to every other tracker. On (re)connect
 * it sends   "TRACKER_SYNC <tracker_no> <instance_id>"   followed by a full
 * snapshot of its state (as ops), and then streams every new op as it is
 * committed. "NOP" heartbeats are sent when idle so a dead peer is noticed.
 * While a peer is unreachable ops for it are dropped: the snapshot sent on
 * reconnect carries everything it missed (recovery after downtime).
 *
 * The receiving side applies the ops with apply_op(). If a peer tracker shows
 * up with a NEW instance_id (it restarted and lost its memory), our own
 * outgoing link to it is reset so that it immediately gets our snapshot.
 */
void start_sync(int my_no, const std::vector<std::pair<std::string, int>> &peers);
void sync_broadcast(const std::string &op);   // queue op for all connected peers
void handle_sync_connection(int fd, const std::string &hello);  // inbound link
