#include "rottr/saf_fs.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string>
#include <sys/stat.h>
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

std::string saf_save_root() {
    const char* env = std::getenv("ROTTR_SAVE_DIR");
    if (env != nullptr && env[0] != '\0') return env;
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') return std::string(home) + "/.rottr";
    return "/tmp/rottr_saves";
}

std::string saf_overlay_root() {
    const char* env = std::getenv("ROTTR_OVERLAY_DIR");
    if (env != nullptr && env[0] != '\0') return env;
    return saf_save_root() + "/overlay";
}

namespace {

std::string trimWindowsPath(const std::string& path) {
    std::string result = path;
    for (char& c : result) {
        if (c == '\\') c = '/';
    }
    if (result.rfind("//?/", 0) == 0 || result.rfind("//./", 0) == 0)
        result.erase(0, 4);
    if (result.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(result[0])) && result[1] == ':')
        result.erase(0, 2);
    while (!result.empty() && result.front() == '/') result.erase(result.begin());
    while (result.size() > 1 && result.back() == '/') result.pop_back();
    return result;
}

bool prefixMatch(const std::string& lowerPath, const std::string& lowerPrefix,
                 size_t& prefixLength) {
    if (lowerPrefix.empty() || lowerPath.size() < lowerPrefix.size()) return false;
    if (lowerPath.compare(0, lowerPrefix.size(), lowerPrefix) != 0) return false;
    if (lowerPath.size() != lowerPrefix.size() &&
        lowerPath[lowerPrefix.size()] != '/')
        return false;
    prefixLength = lowerPrefix.size();
    return true;
}

std::string sanitizeRelative(const std::string& relative) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : relative) {
        if (c == '\\') c = '/';
        if (c == '/') {
            if (!current.empty()) {
                if (current == "..") {
                    if (!parts.empty()) parts.pop_back();
                } else if (current != ".") {
                    parts.push_back(current);
                }
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        if (current == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (current != ".") {
            parts.push_back(current);
        }
    }
    std::string result;
    for (const std::string& part : parts) {
        if (!result.empty()) result.push_back('/');
        result += part;
    }
    return result;
}

std::string canonicalFirstComponent(const std::string& component) {
    const std::string lower = toLower(component);
    if (lower == "documents") return "Documents";
    if (lower == "appdata") return "AppData";
    if (lower == "roaming") return "Roaming";
    if (lower == "local") return "Local";
    if (lower == "locallow") return "LocalLow";
    if (lower == "saved games") return "Saved Games";
    if (lower == "desktop") return "Desktop";
    if (lower == "downloads") return "Downloads";
    if (lower == "music") return "Music";
    if (lower == "pictures") return "Pictures";
    if (lower == "videos") return "Videos";
    if (lower == "favorites") return "Favorites";
    if (lower == "contacts") return "Contacts";
    if (lower == "links") return "Links";
    if (lower == "searches") return "Searches";
    return component;
}

std::string joinUnder(const std::string& root, const std::string& relative) {
    if (relative.empty()) return root;
    if (root.empty()) return relative;
    if (root.back() == '/') return root + relative;
    return root + "/" + relative;
}

std::string canonicalProfileRelative(const std::string& relative) {
    std::string sanitized = sanitizeRelative(relative);
    const size_t slash = sanitized.find('/');
    const std::string first = slash == std::string::npos
            ? sanitized : sanitized.substr(0, slash);
    std::string canonical = canonicalFirstComponent(first);
    if (slash != std::string::npos) canonical += sanitized.substr(slash);
    return canonical;
}

bool isDirectoryPath(const std::string& path) {
    struct stat status {};
    return !path.empty() && ::stat(path.c_str(), &status) == 0 &&
           S_ISDIR(status.st_mode);
}

bool pathExists(const std::string& path) {
    struct stat status {};
    return !path.empty() && ::stat(path.c_str(), &status) == 0;
}

} // namespace

PathTranslation saf_translate_path(const std::string& path, bool forWrite) {
    PathTranslation result;
    result.guestPath = path;
    result.hostPath = path;

    const std::string trimmed = trimWindowsPath(path);
    const std::string lower = toLower(trimmed);
    size_t prefixLength = 0;

    const std::string saveRoot = saf_save_root();
    if (prefixMatch(lower, "users/player", prefixLength)) {
        const std::string relative =
                canonicalProfileRelative(trimmed.substr(prefixLength));
        result.hostPath = joinUnder(saveRoot, relative);
        return result;
    }
    if (prefixMatch(lower, "programdata", prefixLength)) {
        const std::string relative = sanitizeRelative(trimmed.substr(prefixLength));
        result.hostPath = joinUnder(saveRoot + "/ProgramData", relative);
        return result;
    }

    std::string gameRoot = saf_virtual_game_root();
    std::string relative;
    bool gamePath = false;
    if (prefixMatch(lower, gameRoot, prefixLength)) {
        relative = sanitizeRelative(trimmed.substr(prefixLength));
        gamePath = true;
    } else if (saf_available() && !trimmed.empty() &&
               trimmed.find(':') == std::string::npos &&
               trimmed.front() != '/' && trimmed.rfind("./", 0) != 0 &&
               trimmed.rfind("../", 0) != 0) {
        relative = sanitizeRelative(trimmed);
        gamePath = true;
    }
    if (!gamePath) return result;

    result.virtualGame = true;
    result.gameRelative = relative;
    result.safReadable = true;
    const std::string overlayPath = joinUnder(saf_overlay_root(), relative);
    if (forWrite) {
        result.hostPath = overlayPath;
        result.overlay = true;
    } else if (pathExists(overlayPath)) {
        result.hostPath = overlayPath;
        result.overlay = true;
    }
    return result;
}

bool saf_make_parent_directories(const std::string& filePath) {
    const size_t slash = filePath.find_last_of('/');
    if (slash == std::string::npos) return true;
    const std::string directory = filePath.substr(0, slash);
    if (directory.empty()) return true;
    std::string current;
    size_t position = 0;
    if (directory[0] == '/') {
        current = "/";
        position = 1;
    }
    while (position <= directory.size()) {
        const size_t next = directory.find('/', position);
        const size_t end = next == std::string::npos ? directory.size() : next;
        const std::string part = directory.substr(position, end - position);
        if (!part.empty()) {
            if (!current.empty() && current.back() != '/') current += "/";
            current += part;
            if (::mkdir(current.c_str(), 0777) != 0 && errno != EEXIST) {
                if (!isDirectoryPath(current)) return false;
            }
        }
        if (next == std::string::npos) break;
        position = next + 1;
    }
    return isDirectoryPath(directory);
}

int saf_open_write_path(const std::string& path) {
    PathTranslation translation = saf_translate_path(path, true);
    if (!saf_make_parent_directories(translation.hostPath)) return -1;
    return ::open(translation.hostPath.c_str(),
                  O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0666);
}

void saf_set_save_root(const std::string& root) {
    if (!root.empty()) setenv("ROTTR_SAVE_DIR", root.c_str(), 1);
    saf_set_writer([](const std::string& path) -> int {
        return saf_open_write_path(path);
    });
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