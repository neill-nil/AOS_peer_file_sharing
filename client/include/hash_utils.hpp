#pragma once
#include <string>
#include <vector>

static const long long PIECE_SIZE = 512 * 1024;  // 512KB pieces

std::string sha1_hex(const char *data, size_t len);

// Stream the file once (one 512KB buffer, so 1GB files are fine) and produce
// the size, the SHA1 of every piece and the SHA1 of the whole file.
bool hash_file(const std::string &path, long long &size,
               std::vector<std::string> &piece_hashes, std::string &file_hash);

// SHA1 of an entire file (used to verify a finished download).
bool sha1_file(const std::string &path, std::string &file_hash);
