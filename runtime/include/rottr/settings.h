// D1: settings / save-game persistence.
//
// A small INI-backed key/value store. It is loaded from a SAF document when
// storage is available and written back through the SAF writer. When no writer
// is registered (the user denied storage) the store keeps defaults in memory
// and never writes.
#pragma once

#include <string>

namespace rottr {

// Loads `path` (game-relative) through SAF if available; otherwise leaves the
// built-in defaults in place.
void settings_load(const std::string& path);

// Writes the current settings back to the loaded path through the SAF writer.
// No-op when storage is unavailable.
void settings_save();

// Returns the value for `key`, or `fallback` when unset.
std::string settings_get(const std::string& key,
                         const std::string& fallback = std::string());

// Sets `key` and marks the store dirty (persisted on the next save).
void settings_set(const std::string& key, const std::string& value);

}  // namespace rottr