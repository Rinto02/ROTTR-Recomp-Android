// S35: D3D11/DXGI interface coverage audit.
//
// The generated COM tables (com_thunks_gen.*) contain one entry per vtable
// method and one 16-byte IID per interface. A guest call can only reach a real
// implementation when its interface has a method table, an IID the proxy can
// resolve, and a generated thunk for every slot. These helpers report that
// coverage and let the boot report name any gap instead of a call silently
// falling into a stub.
#pragma once

#include <cstdint>
#include <string>

namespace rottr {

struct ComCoverage {
    uint32_t interfaces = 0;
    uint32_t methods = 0;
    uint32_t iids = 0;
    uint32_t methodsWithoutThunk = 0;   // kComThunkTable entry is null
    uint32_t methodsWithoutHostThunk = 0;  // kComHostThunkTable entry is null
    uint32_t interfacesWithoutIid = 0;
    std::string firstInterfaceWithoutIid;
};

// Counts from the generated tables.
ComCoverage com_coverage();

// Copies the 16-byte IID of interface \p ifaceId. Returns false for an
// unknown id or for an interface that has no IID (ID3DInclude is a callback
// interface and has none).
bool com_coverage_iid(uint32_t ifaceId, uint8_t iid[16]);

// Single-line summary for the boot report, e.g.
// "com coverage: 116 interfaces, 2657 methods, 115 IIDs, ...".
std::string com_coverage_summary();

// Machine-readable form with the interface names that have no IID.
std::string com_coverage_json();

// Records com_coverage_summary() in the boot report (probe_log section).
void log_com_coverage();

}  // namespace rottr
