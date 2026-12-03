#include "hash_utils.hpp"

#include <cerrno>
#include <fcntl.h>
#include <openssl/evp.h>
#include <unistd.h>

using namespace std;

static string to_hex(const unsigned char *d, unsigned n) {
    static const char *HEX = "0123456789abcdef";
    string s(n * 2, '0');
    for (unsigned i = 0; i < n; ++i) {
        s[2 * i] = HEX[d[i] >> 4];
        s[2 * i + 1] = HEX[d[i] & 0xf];
    }
    return s;
}

string sha1_hex(const char *data, size_t len) {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    EVP_Digest(data, len, md, &n, EVP_sha1(), nullptr);
    return to_hex(md, n);
}

// Fill buf with up to len bytes (read() may return less than asked).
static ssize_t read_full(int fd, char *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    return (ssize_t)got;
}

static bool hash_impl(const string &path, long long *size, vector<string> *pieces, string &file_hash) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx || EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr) != 1) {
        if (ctx) EVP_MD_CTX_free(ctx);
        close(fd);
        return false;
    }

    vector<char> buf((size_t)PIECE_SIZE);
    long long total = 0;
    bool ok = true;
    while (true) {
        ssize_t n = read_full(fd, buf.data(), buf.size());
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        EVP_DigestUpdate(ctx, buf.data(), (size_t)n);
        if (pieces) pieces->push_back(sha1_hex(buf.data(), (size_t)n));
        total += n;
        if ((size_t)n < buf.size()) break;  // last (short) piece
    }

    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_DigestFinal_ex(ctx, md, &len);
    EVP_MD_CTX_free(ctx);
    close(fd);
    if (!ok) return false;
    file_hash = to_hex(md, len);
    if (size) *size = total;
    return true;
}

bool hash_file(const string &path, long long &size, vector<string> &piece_hashes, string &file_hash) {
    piece_hashes.clear();
    return hash_impl(path, &size, &piece_hashes, file_hash);
}

bool sha1_file(const string &path, string &file_hash) {
    return hash_impl(path, nullptr, nullptr, file_hash);
}
