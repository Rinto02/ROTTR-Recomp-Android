#include "rottr/saf_fs.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace rottr {

namespace {
std::mutex g_safMutex;
std::vector<SafEntry> g_entries;
std::map<std::string, size_t> g_index; // lowercased key -> index in g_entries
std::function<int(const std::string&)> g_opener;
} // namespace

void saf_index_reset() {
    std::lock_guard<std::mutex> lock(g_safMutex);
    for (auto& e : g_entries) {
        if (e.fd >= 0) {
            ::close(e.fd);
            e.fd = -1;
        }
    }
    g_entries.clear();
    g_index.clear();
}

void saf_index_add(const std::string& relativePath, const std::string& uri,
                   uint64_t size, bool isDir) {
    std::lock_guard<std::mutex> lock(g_safMutex);
    const std::string key = saf_normalize_path(relativePath);
    if (key.empty()) return;
    SafEntry e;
    e.relativePath = key;
    e.uri = uri;
    e.size = size;
    e.isDir = isDir;
    e.fd = -1;
    const size_t idx = g_entries.size();
    g_entries.push_back(std::move(e));
    g_index[key] = idx;
}

void saf_set_opener(std::function<int(const std::string& uri)> opener) {
    std::lock_guard<std::mutex> lock(g_safMutex);
    g_opener = std::move(opener);
}

bool saf_available() {
    std::lock_guard<std::mutex> lock(g_safMutex);
    return !g_entries.empty();
}

static std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

static std::string normalizeBasic(const std::string& path) {
    std::string result = path;
    // Backslashes to slashes.
    for (char& c : result) if (c == '\\') c = '/';
    // Strip drive letter.
    if (result.size() >= 2 && std::isalpha(static_cast<unsigned char>(result[0])) &&
        result[1] == ':') {
        result.erase(0, 2);
    }
    // Collapse leading slashes.
    while (!result.empty() && result.front() == '/') result.erase(result.begin());
    // Remove "." segments.
    // Simple: lowercase.
    result = toLower(result);
    // Remove trailing slash.
    while (result.size() > 1 && result.back() == '/') result.pop_back();
    return result;
}

namespace {
// Normalized (lowercase, slash-separated, no drive) virtual game root. Guarded
// by its own mutex because saf_normalize_path runs under g_safMutex.
std::mutex g_rootMutex;
std::string g_virtualGameRoot =
        "program files (x86)/steam/steamapps/common/rise of the tomb raider";
} // namespace

void saf_set_virtual_game_root(const std::string& rootPath) {
    const std::string normalized = normalizeBasic(rootPath);
    std::lock_guard<std::mutex> lock(g_rootMutex);
    g_virtualGameRoot = normalized;
}

std::string saf_virtual_game_root() {
    std::lock_guard<std::mutex> lock(g_rootMutex);
    return g_virtualGameRoot;
}

std::string saf_normalize_path(const std::string& path) {
    std::string result = normalizeBasic(path);
    std::string root;
    {
        std::lock_guard<std::mutex> lock(g_rootMutex);
        root = g_virtualGameRoot;
    }
    if (!root.empty() && result.size() >= root.size() &&
        result.compare(0, root.size(), root) == 0 &&
        (result.size() == root.size() || result[root.size()] == '/')) {
        result.erase(0, root.size());
        while (!result.empty() && result.front() == '/') result.erase(result.begin());
    }
    return result;
}

const SafEntry* saf_lookup(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_safMutex);
    const std::string key = saf_normalize_path(path);
    auto it = g_index.find(key);
    if (it == g_index.end()) return nullptr;
    return &g_entries[it->second];
}

bool saf_stat(const std::string& path, uint64_t& size, bool& isDir) {
    const SafEntry* e = saf_lookup(path);
    if (!e) return false;
    size = e->size;
    isDir = e->isDir;
    return true;
}

int saf_open(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_safMutex);
    const std::string key = saf_normalize_path(path);
    auto it = g_index.find(key);
    if (it == g_index.end()) return -1;
    SafEntry& e = g_entries[it->second];
    if (e.isDir) return -1;
    if (e.fd >= 0) return e.fd;
    if (!g_opener) return -1;
    int fd = g_opener(e.uri);
    if (fd >= 0) e.fd = fd;
    return fd;
}

void saf_close_fd(int fd) {
    if (fd < 0) return;
    ::close(fd);
    std::lock_guard<std::mutex> lock(g_safMutex);
    for (auto& e : g_entries) {
        if (e.fd == fd) e.fd = -1;
    }
}

long saf_pread(int fd, void* buffer, size_t count, uint64_t offset) {
    if (fd < 0 || buffer == nullptr) return -1;
    // Use pread if available.
    ssize_t got = ::pread(fd, buffer, count, static_cast<off_t>(offset));
    return static_cast<long>(got);
}

std::function<int(const std::string&)> g_writer;
void saf_set_writer(std::function<int(const std::string& path)> writer) {
    std::lock_guard<std::mutex> lock(g_safMutex);
    g_writer = std::move(writer);
}

bool saf_write_file(const std::string& path, const void* data, size_t size) {
    std::function<int(const std::string&)> writer;
    {
        std::lock_guard<std::mutex> lock(g_safMutex);
        writer = g_writer;
    }
    if (!writer || data == nullptr || size == 0) return false;
    const int fd = writer(path);
    if (fd < 0) return false;
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (done < size) {
        const ssize_t wrote = ::write(fd, bytes + done, size - done);
        if (wrote <= 0) {
            ::close(fd);
            return false;
        }
        done += static_cast<size_t>(wrote);
    }
    ::close(fd);
    return true;
}

std::vector<std::string> saf_listdir(const std::string& dir) {
    std::vector<std::string> names;
    std::lock_guard<std::mutex> lock(g_safMutex);
    const std::string base = saf_normalize_path(dir);
    // Find entries whose parent is base.
    for (const auto& e : g_entries) {
        const std::string& key = e.relativePath;
        if (key == base) continue;
        // parent
        size_t slash = key.find_last_of('/');
        std::string parent = (slash == std::string::npos) ? std::string() : key.substr(0, slash);
        if (parent == base) {
            std::string name = (slash == std::string::npos) ? key : key.substr(slash + 1);
            names.push_back(name);
        }
    }
    return names;
}

void saf_shutdown() {
    saf_index_reset();
    std::lock_guard<std::mutex> lock(g_safMutex);
    g_opener = nullptr;
    g_writer = nullptr;
}

} // namespace rottr