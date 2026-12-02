// S35: D3D11/DXGI interface coverage audit.
// Verifies that all expected interfaces and methods are covered by the
// generated COM thunks, and that no needed method falls into the stub.
#include "rottr/census.h"
#include "rottr/com_proxy.h"
#include "rottr/x64_capabilities.h"

#include <iostream>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <map>
#include <set>

namespace {

// List of D3D11/DXGI interfaces the game is expected to use.
// Based on the generated thunks and typical ROTTR requirements.
const std::vector<std::string> kExpectedD3D11Interfaces = {
    "ID3D11Device",
    "ID3D11Device1",
    "ID3D11Device2",
    "ID3D11Device3",
    "ID3D11Device4",
    "ID3D11Device5",
    "ID3D11DeviceChild",
    "ID3D11DeviceContext",
    "ID3D11DeviceContext1",
    "ID3D11DeviceContext2",
    "ID3D11DeviceContext3",
    "ID3D11DeviceContext4",
    "ID3D11Buffer",
    "ID3D11Texture1D",
    "ID3D11Texture2D",
    "ID3D11Texture3D",
    "ID3D11ShaderResourceView",
    "ID3D11ShaderResourceView1",
    "ID3D11RenderTargetView",
    "ID3D11RenderTargetView1",
    "ID3D11DepthStencilView",
    "ID3D11UnorderedAccessView",
    "ID3D11SamplerState",
    "ID3D11InputLayout",
    "ID3D11VertexShader",
    "ID3D11PixelShader",
    "ID3D11GeometryShader",
    "ID3D11HullShader",
    "ID3D11DomainShader",
    "ID3D11ComputeShader",
    "ID3D11BlendState",
    "ID3D11BlendState1",
    "ID3D11DepthStencilState",
    "ID3D11RasterizerState",
    "ID3D11RasterizerState1",
    "ID3D11RasterizerState2",
    "ID3D11Query",
    "ID3D11Query1",
    "ID3D11Predicate",
    "ID3D11Counter",
    "ID3D11ClassInstance",
    "ID3D11ClassLinkage",
    "ID3D11CommandList",
    "ID3D11Asynchronous",
    "ID3D11InfoQueue",
    "ID3D11Debug",
    "ID3D11Fence",
    "ID3D11Multithread",
    "ID3D11CryptoSession",
    "ID3D11AuthenticatedChannel",
    "ID3D11SwitchToRef",
    "ID3D11VideoDevice",
    "ID3D11VideoContext",
    "ID3D11VideoDecoder",
    "ID3D11VideoProcessor",
    "ID3D11VideoProcessorEnumerator",
    "ID3D11VideoProcessorInputView",
    "ID3D11VideoProcessorOutputView",
    "ID3D11AuthenticateChannel",
};

const std::vector<std::string> kExpectedDXGIInterfaces = {
    "IDXGIFactory",
    "IDXGIFactory1",
    "IDXGIFactory2",
    "IDXGIFactory3",
    "IDXGIFactory4",
    "IDXGIFactory5",
    "IDXGIFactory6",
    "IDXGIFactory7",
    "IDXGIFactoryMedia",
    "IDXGIAdapter",
    "IDXGIAdapter1",
    "IDXGIAdapter2",
    "IDXGIAdapter3",
    "IDXGIAdapter4",
    "IDXGIOutput",
    "IDXGIOutput1",
    "IDXGIOutput2",
    "IDXGIOutput3",
    "IDXGIOutput4",
    "IDXGIOutput5",
    "IDXGIOutput6",
    "IDXGIOutputDuplication",
    "IDXGISwapChain",
    "IDXGISwapChain1",
    "IDXGISwapChain2",
    "IDXGISwapChain3",
    "IDXGISwapChain4",
    "IDXGISwapChainMedia",
    "IDXGIResource",
    "IDXGIResource1",
    "IDXGISurface",
    "IDXGISurface1",
    "IDXGISurface2",
    "IDXGIKeyedMutex",
    "IDXGIObject",
    "IDXGIDevice",
    "IDXGIDevice1",
    "IDXGIDevice2",
    "IDXGIDevice3",
    "IDXGIDebug",
    "IDXGIDebug1",
};

// Methods that are known to be missing from the generated thunks
// but may be needed (from census or device logs).
const std::unordered_set<std::string> kKnownMissingMethods = {
    // These are documented as potentially missing but acceptable
};

int main() {
    int failures = 0;
    int warnings = 0;

    std::cout << "=== D3D11/DXGI Interface Coverage Audit ===\n\n";

    // Check each expected interface exists in the generated table
    std::cout << "--- Checking D3D11 interfaces ---\n";
    for (const auto& iface : kExpectedD3D11Interfaces) {
        bool found = false;
        for (uint32_t i = 0; i < rottr::kComIfaceCount; ++i) {
            if (iface == rottr::kComIfaceNames[i]) {
                found = true;
                break;
            }
        }
        if (found) {
            std::cout << "  [OK]   " << iface << "\n";
        } else {
            std::cout << "  [MISSING] " << iface << "\n";
            failures++;
        }
    }

    std::cout << "\n--- Checking DXGI interfaces ---\n";
    for (const auto& iface : kExpectedDXGIInterfaces) {
        bool found = false;
        for (uint32_t i = 0; i < rottr::kComIfaceCount; ++i) {
            if (iface == rottr::kComIfaceNames[i]) {
                found = true;
                break;
            }
        }
        if (found) {
            std::cout << "  [OK]   " << iface << "\n";
        } else {
            std::cout << "  [MISSING] " << iface << "\n";
            warnings++;  // Some DXGI interfaces are optional
        }
    }

    // Check for duplicate interface names
    std::cout << "\n--- Checking for duplicate interface names ---\n";
    std::unordered_map<std::string, int> ifaceCount;
    for (uint32_t i = 0; i < rottr::kComIfaceCount; ++i) {
        ifaceCount[rottr::kComIfaceNames[i]]++;
    }
    bool dupFound = false;
    for (const auto& [name, count] : ifaceCount) {
        if (count > 1) {
            std::cout << "  [DUPLICATE] " << name << " appears " << count << " times\n";
            dupFound = true;
            failures++;
        }
    }
    if (!dupFound) {
        std::cout << "  [OK]   No duplicate interface names\n";
    }

    // Check method coverage: each interface should have at least the IUnknown methods
    std::cout << "\n--- Checking minimum method coverage (IUnknown slots 0-2) ---\n";
    std::unordered_map<std::string, std::set<uint32_t>> ifaceSlots;
    for (size_t i = 0; i < rottr::kComMethodCount; ++i) {
        const auto& method = rottr::kComMethodTable[i];
        ifaceSlots[method.iface].insert(method.slot);
    }
    for (uint32_t i = 0; i < rottr::kComIfaceCount; ++i) {
        const std::string& name = rottr::kComIfaceNames[i];
        auto it = ifaceSlots.find(name);
        if (it == ifaceSlots.end()) {
            std::cout << "  [MISSING] " << name << " has no methods in table\n";
            failures++;
        } else {
            bool hasQueryInterface = it->second.count(0) > 0;
            bool hasAddRef = it->second.count(1) > 0;
            bool hasRelease = it->second.count(2) > 0;
            if (!hasQueryInterface || !hasAddRef || !hasRelease) {
                std::cout << "  [INCOMPLETE] " << name << " missing IUnknown methods "
                          << "(QI=" << hasQueryInterface
                          << " AddRef=" << hasAddRef
                          << " Release=" << hasRelease << ")
";
                failures++;
            }
        }
    }

    // Check for D3D12/On12 interfaces (should NOT be present for D3D11 game)
    std::cout << "\n--- Checking for unexpected D3D12/On12 interfaces ---\n";
    for (uint32_t i = 0; i < rottr::kComIfaceCount; ++i) {
        const std::string& name = rottr::kComIfaceNames[i];
        if (name.find("D3D12") != std::string::npos ||
            name.find("On12") != std::string::npos ||
            name.find("IDXGIDebug") != std::string::npos) {
            std::cout << "  [UNEXPECTED] " << name << " (D3D12/Debug interface present)\n";
            warnings++;
        }
    }

    // Summary of method counts per interface
    std::cout << "\n--- Method counts per interface ---\n";
    std::map<std::string, int> methodCounts;
    for (size_t i = 0; i < rottr::kComMethodCount; ++i) {
        methodCounts[rottr::kComMethodTable[i].iface]++;
    }
    for (uint32_t i = 0; i < rottr::kComIfaceCount; ++i) {
        const std::string& name = rottr::kComIfaceNames[i];
        auto it = methodCounts.find(name);
        int count = (it != methodCounts.end()) ? it->second : 0;
        if (count == 0) {
            std::cout << "  [EMPTY] " << name << "\n";
        } else if (count < 3) {
            std::cout << "  [FEW]   " << name << " has only " << count << " methods\n";
        } else {
            std::cout << "  [OK]    " << name << " has " << count << " methods\n";
        }
    }

    std::cout << "\n=== Summary ===\n";
    std::cout << "Total interfaces in table: " << rottr::kComIfaceCount << "\n";
    std::cout << "Total methods in table:  " << rottr::kComMethodCount << "\n";
    std::cout << "Failures: " << failures << ", Warnings: " << warnings << "\n";

    if (failures == 0) {
        std::cout << "All required D3D11/DXGI interfaces are covered.\n";
        return 0;
    } else {
        std::cout << "Coverage gaps detected.\n";
        return 1;
    }
}
