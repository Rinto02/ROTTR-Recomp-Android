// D1: settings / save-game persistence implementation.
#include "rottr/settings.h"

#include "rottr/saf_fs.h"

#include <cstddef>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace rottr {
namespace {

std::mutex g_mutex;
std::map<std::string, std::string> g_values;
std::string g_path;
bool g_dirty = false;

std::string trim(const std::string& text) {
    size_t begin = 0;
    while (begin < text.size() &&
           (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r'))
        ++begin;
    size_t end = text.size();
    while (end > begin &&
           (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r'))
        --end;
    return text.substr(begin, end - begin);
}

void applyDefaults() {
    g_values["window.width"] = "1920";
    g_values["window.height"] = "1080";
    g_values["window.fullscreen"] = "0";
    g_values["audio.master"] = "1.0";
    g_values["audio.music"] = "1.0";
    g_values["audio.sfx"] = "1.0";
    g_values["graphics.quality"] = "high";
    g_values["graphics.shadows"] = "1";
    g_values["graphics.ssao"] = "1";
    g_values["graphics.render_scale"] = "100";
    g_values["control.bindings"] = "default";
    g_values["launch.command_line"] = "";
}

std::string serialize() {
    std::string out;
    for (const auto& kv : g_values) {
        out += kv.first;
        out += '=';
        out += kv.second;
        out += '\n';
    }
    return out;
}

void parse(const std::string& text) {
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t eol = text.find('\n', pos);
        const std::string line =
                trim(text.substr(pos, eol == std::string::npos ? eol : eol - pos));
        pos = (eol == std::string::npos) ? text.size() : eol + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        if (!key.empty()) g_values[key] = value;
    }
}

}  // namespace

void settings_load(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_path = path;
    if (!saf_available() || path.empty()) {
        applyDefaults();
        return;
    }
    const int fd = saf_open(path);
    if (fd < 0) {
        applyDefaults();
        return;
    }
    std::string contents;
    char buffer[4096];
    uint64_t offset = 0;
    for (;;) {
        const long got = saf_pread(fd, buffer, sizeof(buffer), offset);
        if (got <= 0) break;
        contents.append(buffer, static_cast<size_t>(got));
        offset += static_cast<uint64_t>(got);
    }
    saf_close_fd(fd);
    if (contents.empty()) applyDefaults();
    parse(contents);
}

void settings_save() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_path.empty() || !g_dirty || !saf_available()) return;
    const std::string data = serialize();
    if (saf_write_file(g_path, data.data(), data.size())) g_dirty = false;
}

std::string settings_get(const std::string& key,
                         const std::string& fallback) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_values.find(key);
    return it == g_values.end() ? fallback : it->second;
}

void settings_set(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_values[key] = value;
    g_dirty = true;
}

}  // namespace rottr