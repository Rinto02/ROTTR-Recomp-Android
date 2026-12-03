// S35: D3D11/DXGI interface coverage audit.
//
// Reads the generated COM tables and reports how many interfaces, methods and
// IIDs the runtime can serve, so a gap is visible in the boot report instead of
// surfacing later as an E_NOTIMPL from a guest call.
#include "rottr/com_coverage.h"

#ifdef ROTTR_HAVE_COM_GEN

#include "com_thunks_gen.h"

#include "rottr/boot_report.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace rottr {
namespace {

const ComIfaceIid* iidEntryForName(const char* name) {
    for (size_t i = 0; i < kComIfaceIidCount; ++i) {
        if (std::strcmp(kComIfaceIids[i].iface, name) == 0)
            return &kComIfaceIids[i];
    }
    return nullptr;
}

std::vector<const char*> interfacesWithoutIid() {
    std::vector<const char*> missing;
    for (uint32_t i = 0; i < kComIfaceCount; ++i) {
        if (iidEntryForName(kComIfaceNames[i]) == nullptr)
            missing.push_back(kComIfaceNames[i]);
    }
    return missing;
}

std::string quoteJson(const char* text) {
    std::string out = "\"";
    for (const char* p = text; p != nullptr && *p != '\0'; ++p) {
        if (*p == '"' || *p == '\\') out += '\\';
        out += *p;
    }
    out += '"';
    return out;
}

}  // namespace

ComCoverage com_coverage() {
    ComCoverage coverage;
    coverage.interfaces = kComIfaceCount;
    coverage.methods = static_cast<uint32_t>(kComMethodCount);
    coverage.iids = static_cast<uint32_t>(kComIfaceIidCount);
    for (size_t i = 0; i < kComMethodCount; ++i) {
        if (kComThunkTable[i] == nullptr) ++coverage.methodsWithoutThunk;
        if (kComHostThunkTable[i] == nullptr) ++coverage.methodsWithoutHostThunk;
    }
    const std::vector<const char*> missing = interfacesWithoutIid();
    coverage.interfacesWithoutIid = static_cast<uint32_t>(missing.size());
    if (!missing.empty()) coverage.firstInterfaceWithoutIid = missing.front();
    return coverage;
}

bool com_coverage_iid(uint32_t ifaceId, uint8_t iid[16]) {
    if (iid == nullptr || ifaceId >= kComIfaceCount) return false;
    const ComIfaceIid* entry = iidEntryForName(kComIfaceNames[ifaceId]);
    if (entry == nullptr) return false;
    std::memcpy(iid, entry->bytes, 16);
    return true;
}

std::string com_coverage_summary() {
    const ComCoverage coverage = com_coverage();
    char line[256];
    std::snprintf(line, sizeof(line),
                  "com coverage: %u interfaces, %u methods, %u IIDs, "
                  "%u methods without thunk, %u interfaces without IID",
                  coverage.interfaces, coverage.methods, coverage.iids,
                  coverage.methodsWithoutThunk, coverage.interfacesWithoutIid);
    std::string out = line;
    if (coverage.interfacesWithoutIid != 0) {
        out += " (";
        out += coverage.firstInterfaceWithoutIid;
        if (coverage.interfacesWithoutIid > 1) out += ", ...";
        out += ")";
    }
    return out;
}

std::string com_coverage_json() {
    const ComCoverage coverage = com_coverage();
    char counts[256];
    std::snprintf(counts, sizeof(counts),
                  "\"interfaces\":%u,\"methods\":%u,\"iids\":%u,"
                  "\"methods_without_thunk\":%u,"
                  "\"methods_without_host_thunk\":%u,"
                  "\"interfaces_without_iid\":[",
                  coverage.interfaces, coverage.methods, coverage.iids,
                  coverage.methodsWithoutThunk, coverage.methodsWithoutHostThunk);
    std::string json = "{";
    json += counts;
    const std::vector<const char*> missing = interfacesWithoutIid();
    for (size_t i = 0; i < missing.size(); ++i) {
        if (i != 0) json += ",";
        json += quoteJson(missing[i]);
    }
    json += "]}";
    return json;
}

void log_com_coverage() {
    logBootReport(com_coverage_summary().c_str());
}

}  // namespace rottr

#endif  // ROTTR_HAVE_COM_GEN
