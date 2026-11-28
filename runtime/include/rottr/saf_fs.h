#pragma once

#include <cstdint>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace rottr {

struct SafEntry {
    std::string relativePath; // lowercased, slash-separated key
    std::string uri;
    uint64_t size = 0;
    bool isDir = false;
    int fd = -1;
};

void saf_index_reset();
void saf_index_add(const std::string& relativePath, const std::string& uri,
                   uint64_t size, bool isDir);

void saf_set_opener(std::function<int(const std::string& uri)> opener);
bool saf_available();

std::string saf_normalize_path(const std::string& path);

// Returns pointer to entry or nullptr. Does not open.
const SafEntry* saf_lookup(const std::string& path);
bool saf_stat(const std::string& path, uint64_t& size, bool& isDir);

// Open (lazy) and return fd, or -1 on failure.
int saf_open(const std::string& path);
void saf_close_fd(int fd);

// Read count bytes at offset from fd.
long saf_pread(int fd, void* buffer, size_t count, uint64_t offset);

std::vector<std::string> saf_listdir(const std::string& dir);

void saf_shutdown();

} // namespace rottr