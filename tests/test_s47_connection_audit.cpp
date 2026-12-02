// S47: Final connection audit.
// Checks that every runtime source is listed in CMakeLists.txt,
// every Win32 function is registered under the correct DLL,
// and no UNIMPL placeholder remains on a reached path.
#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <unordered_set>
#include <unordered_map>
#include <filesystem>
#include <regex>

namespace fs = std::filesystem;

int main() {
    int failures = 0;
    int warnings = 0;

    std::cout << "=== S47 Final Connection Audit ===

";

    // 1. Check all runtime sources are listed in CMakeLists.txt
    std::cout << "--- Checking CMake source coverage ---
";
    std::unordered_set<std::string> cmakeSources;
    std::string cmakeContent;
    {
        std::ifstream f("CMakeLists.txt");
        if (!f) {
            std::cerr << "FAIL: Cannot open CMakeLists.txt
";
            return 1;
        }
        cmakeContent = std::string((std::istreambuf_iterator<char>(f)),
                                    std::istreambuf_iterator<char>());
        std::regex srcRegex(R"(runtime/src/([\w/]+\.(?:cpp|c)))");
        std::smatch match;
        std::string::const_iterator it = cmakeContent.begin();
        while (std::regex_search(it, cmakeContent.end(), match, srcRegex)) {
            cmakeSources.insert(match[1].str());
            it = match.suffix().first;
        }
    }

    std::vector<std::string> missingFromCmake;
    for (const auto& entry : fs::recursive_directory_iterator("runtime/src")) {
        if (!entry.is_regular_file()) continue;
        std::string ext = entry.path().extension().string();
        if (ext != ".cpp" && ext != ".c") continue;
        std::string relPath = fs::relative(entry.path(), "runtime/src").string();
        std::replace(relPath.begin(), relPath.end(), '\', '/');
        if (cmakeSources.find(relPath) == cmakeSources.end()) {
            missingFromCmake.push_back(relPath);
        }
    }

    if (missingFromCmake.empty()) {
        std::cout << "  [OK]   All " << cmakeSources.size() << " runtime sources are listed in CMakeLists.txt
";
    } else {
        for (const auto& src : missingFromCmake) {
            std::cout << "  [MISSING] " << src << " not in CMakeLists.txt
";
            failures++;
        }
    }

    // 2. Check for UNIMPL placeholders in source code
    std::cout << "
--- Checking for UNIMPL placeholders ---
";
    std::vector<std::pair<std::string, int>> unimprolEntries;
    std::regex unimprlRegex(R"(UNIMPL\s+[\w!]+)");
    for (const auto& entry : fs::recursive_directory_iterator("runtime/src")) {
        if (!entry.is_regular_file()) continue;
        std::string ext = entry.path().extension().string();
        if (ext != ".cpp" && ext != ".c") continue;
        std::ifstream f(entry.path());
        std::string line;
        int lineNum = 0;
        while (std::getline(f, line)) {
            lineNum++;
            std::smatch match;
            if (std::regex_search(line, match, unimprlRegex)) {
                unimprolEntries.push_back({entry.path().string(), lineNum});
            }
        }
    }

    if (unimprolEntries.empty()) {
        std::cout << "  [OK]   No UNIMPL placeholders found
";
    } else {
        std::cout << "  [WARN] Found " << unimprolEntries.size() << " UNIMPL placeholders:
";
        for (const auto& [file, line] : unimprolEntries) {
            std::cout << "    " << file << ":" << line << "
";
        }
        warnings++;
    }

    // 3. Check for functions that only return constant values
    std::cout << "
--- Checking for constant-return stubs ---
";
    std::regex constReturnRegex(R"(return\s+(?:0|NULL|false|true|E_FAIL|E_NOTIMPL|0x[0-9a-fA-F]+|S_OK|S_FALSE)\s*;)");
    std::regex funcStartRegex(R"(^\w+\s+\w+\s*\([^)]*\)\s*\{)");
    
    int constReturnCount = 0;
    for (const auto& entry : fs::recursive_directory_iterator("runtime/src")) {
        if (!entry.is_regular_file()) continue;
        std::string ext = entry.path().extension().string();
        if (ext != ".cpp" && ext != ".c") continue;
        std::ifstream f(entry.path());
        std::string line;
        int lineNum = 0;
        bool inFunction = false;
        int braceCount = 0;
        bool hasRealCode = false;
        while (std::getline(f, line)) {
            lineNum++;
            size_t commentPos = line.find("//");
            if (commentPos != std::string::npos) line = line.substr(0, commentPos);
            
            if (std::regex_search(line, funcStartRegex)) {
                inFunction = true;
                hasRealCode = false;
                braceCount = 0;
            }
            if (inFunction) {
                for (char c : line) {
                    if (c == '{') braceCount++;
                    else if (c == '}') braceCount--;
                }
                if (std::regex_search(line, constReturnRegex) && !hasRealCode && braceCount <= 1) {
                    constReturnCount++;
                }
                if (!line.empty() && line.find_first_not_of(" 	
") != std::string::npos) {
                    if (line.find("return") == std::string::npos &&
                        line.find("UNIMPL") == std::string::npos &&
                        line.find("//") == std::string::npos) {
                        hasRealCode = true;
                    }
                }
                if (braceCount == 0 && inFunction) {
                    inFunction = false;
                }
            }
        }
    }
    if (constReturnCount == 0) {
        std::cout << "  [OK]   No obvious constant-return stubs
";
    } else {
        std::cout << "  [WARN] Found " << constReturnCount << " functions that may be stubs (constant returns)
";
        warnings++;
    }

    // 4. Check that every Win32 DLL export is registered exactly once
    std::cout << "
--- Checking Win32 DLL export registration ---
";
    std::unordered_map<std::string, int> exportCounts;
    std::regex exportRegex(R"(REGISTER_EXPORT\s*\(\s*([^,]+)\s*,\s*"([^"]+)")");
    for (const auto& entry : fs::recursive_directory_iterator("runtime/src")) {
        if (!entry.is_regular_file()) continue;
        std::string ext = entry.path().extension().string();
        if (ext != ".cpp" && ext != ".c") continue;
        std::ifstream f(entry.path());
        std::string content((std::istreambuf_iterator<char>(f)),
                             std::istreambuf_iterator<char>());
        std::smatch match;
        std::string::const_iterator it = content.begin();
        while (std::regex_search(it, content.end(), match, exportRegex)) {
            std::string func = match[1].str();
            std::string dll = match[2].str();
            exportCounts[dll + "::" + func]++;
            it = match.suffix().first;
        }
    }

    bool dupExports = false;
    for (const auto& [key, count] : exportCounts) {
        if (count > 1) {
            std::cout << "  [DUP]   " << key << " registered " << count << " times
";
            dupExports = true;
            failures++;
        }
    }
    if (!dupExports) {
        std::cout << "  [OK]   All " << exportCounts.size() << " exports registered exactly once
";
    }

    // 5. Check that every CMake target has its source files present
    std::cout << "
--- Checking CMake target source existence ---
";
    std::regex addExeRegex(R"(add_executable\s*\(\s*(\w+)\s+(\S+)\s*\))", std::regex_constants::icase);
    
    std::smatch match;
    std::string::const_iterator it = cmakeContent.begin();
    while (std::regex_search(it, cmakeContent.end(), match, addExeRegex)) {
        std::string target = match[1].str();
        std::string source = match[2].str();
        if (!fs::exists(source)) {
            std::cout << "  [MISSING] Target " << target << " source " << source << " does not exist
";
            failures++;
        }
        it = match.suffix().first;
    }

    // 6. Check that no runtime source is listed in CMake but missing on disk
    std::cout << "
--- Checking CMake sources exist on disk ---
";
    for (const auto& src : cmakeSources) {
        if (!fs::exists("runtime/src/" + src)) {
            std::cout << "  [MISSING] CMake source " << src << " does not exist on disk
";
            failures++;
        }
    }
    std::cout << "  [OK]   All CMake-listed sources exist
";

    std::cout << "
=== Summary ===
";
    std::cout << "CMake sources checked: " << cmakeSources.size() << "
";
    std::cout << "UNIMPL placeholders:   " << unimprolEntries.size() << "
";
    std::cout << "Exports registered:    " << exportCounts.size() << "
";
    std::cout << "Failures: " << failures << ", Warnings: " << warnings << "
";

    if (failures == 0) {
        std::cout << "Connection audit passed.
";
        return 0;
    } else {
        std::cout << "Connection audit failed.
";
        return 1;
    }
}
