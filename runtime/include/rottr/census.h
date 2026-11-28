#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rottr {

struct CensusImage {
    std::string name;
    std::vector<uint8_t> bytes;
};

struct CensusResult {
    std::string json;
    std::string summary;
    uint64_t instructionsDecoded = 0;
    size_t imagesAnalyzed = 0;
};

CensusResult analyzeCensus(const std::vector<CensusImage>& images);

}  // namespace rottr
