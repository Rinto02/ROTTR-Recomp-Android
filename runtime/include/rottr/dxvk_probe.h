// S33: report whether the DXVK Native libraries are actually loaded in the
// process and whether their creation entry points resolve.
//
// The probe never guesses: on a build without DXVK, or a platform where the
// loader cannot be queried, the fields stay false and `detail` says why.
#pragma once

#include <string>

namespace rottr {

struct DxvkLibraryProbe {
    // True when this build linked DXVK's D3D11/DXGI libraries.
    bool builtIn = false;
    // True when libdxvk_d3d11.so is mapped and owns D3D11CreateDevice.
    bool d3d11Loaded = false;
    // True when libdxvk_dxgi.so is mapped and owns CreateDXGIFactory2.
    bool dxgiLoaded = false;
    bool d3d11EntryResolved = false;
    bool dxgiEntryResolved = false;
    // Absolute path the loader reports for each library, empty when absent.
    std::string d3d11Path;
    std::string dxgiPath;
    // Honest reason when anything above is false.
    std::string detail;
};

// Queries the dynamic loader. Cheap enough to call per device creation, but the
// caller typically records it once.
DxvkLibraryProbe probeDxvkLibraries();

}  // namespace rottr
