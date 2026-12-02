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

// C-D1: optional writer used to persist settings/save files. The writer opens
// (or creates) the document for `path` writable and returns an fd, or -1. When
// no writer is set (storage denied) writes are skipped and defaults are used.
void saf_set_writer(std::function<int(const std::string& path)> writer);
bool saf_write_file(const std::string& path, const void* data, size_t size);

std::string saf_normalize_path(const std::string& path);

// S12: writable app directory and the save overlay over the read-only game
// folder. User-profile paths (Documents, AppData, Saved Games) map below the
// save root; game paths map below <save root>/overlay and never touch the
// read-only game folder.
struct PathTranslation {
    std::string guestPath;
    std::string hostPath;
    std::string gameRelative;
    bool virtualGame = false;
    bool overlay = false;
    bool safReadable = false;
};

std::string saf_save_root();
std::string saf_overlay_root();
void saf_set_save_root(const std::string& root);
PathTranslation saf_translate_path(const std::string& path, bool forWrite);
bool saf_make_parent_directories(const std::string& filePath);
int saf_open_write_path(const std::string& path);

// Virtual game-root prefix (completed in step D4). Paths below this Windows
// path (for example C:\Program Files (x86)\Steam\steamapps\common\Rise of the
// Tomb Raider\data\x.bin) are stripped to the game-folder-relative key.
// An empty root disables the stripping.
void saf_set_virtual_game_root(const std::string& rootPath);
std::string saf_virtual_game_root();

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