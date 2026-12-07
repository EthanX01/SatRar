#pragma once

#include "satrar/aig/Circuit.hpp"

#include <string>

namespace satrar::aig {

/// Read an ISCAS/ITC BENCH netlist and keep each gate kind.
/// A DFF becomes a primary input at Q and a primary output at D.
class BenchParser {
public:
    [[nodiscard]] static Circuit parse(const std::string& text);
    [[nodiscard]] static Circuit parseFile(const std::string& path);
};

}  // namespace satrar::aig
