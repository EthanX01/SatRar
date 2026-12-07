#pragma once

#include "satrar/aig/Circuit.hpp"

#include <sstream>
#include <string>

namespace satrar::aig {

/// Write a native BENCH file. Inverted edges become shared NOT gates.
/// CONST0 and CONST1 are names, not logic gates.
class BenchWriter {
public:
    [[nodiscard]] static std::string write(const Circuit& circuit);
    static void writeFile(const Circuit& circuit, const std::string& path);
    /// Gate count of the text write() would emit, including alias BUF and shared inverters.
    [[nodiscard]] static std::size_t gateCount(const Circuit& circuit);
};

}  // namespace satrar::aig
