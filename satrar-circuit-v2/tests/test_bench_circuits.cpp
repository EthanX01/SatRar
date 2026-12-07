#include "satrar/aig/BenchParser.hpp"
#include "satrar/analysis/FaultContext.hpp"
#include "satrar/rar/EquivalenceChecker.hpp"
#include "satrar/rar/RarVerifier.hpp"
#include "satrar/rar/SatRarEngine.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

struct Job {
    const char* name;
    const char* relative;
    std::size_t maxPins;
    std::size_t maxVerified;
};

std::filesystem::path benchRoot() {
    return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
           "satrar-cpp/benchmarks/inputs";
}

}  // namespace

int main() {
    const satrar::rar::EquivalenceChecker abc;
    if (!abc.available()) {
        std::fprintf(stderr, "test_bench_circuits: skip, ABC unavailable\n");
        return 77;
    }
    const Job jobs[] = {
        {"b01", "itc99/b01.bench", 0, 400},
        {"c432", "iscas85/c432.bench", 0, 250},
        {"c499", "iscas85/c499.bench", 0, 250},
        {"b13", "itc99/b13.bench", 80, 120},
        {"c3540", "iscas85/c3540.bench", 40, 80},
        {"c6288", "iscas85/c6288.bench", 30, 60},
    };
    const auto root = benchRoot();
    for (const auto& job : jobs) {
        const auto path = root / job.relative;
        std::fprintf(stderr, "%s loading\n", job.name);
        std::fflush(stderr);
        const auto circuit = satrar::aig::BenchParser::parseFile(path.string());
        const auto flat = circuit.strashToAig();
        for (int mask = 0; mask < 8; ++mask) {
            std::vector<bool> pi(circuit.primaryInputIds().size());
            for (std::size_t i = 0; i < pi.size(); ++i) {
                pi[i] = ((mask + static_cast<int>(i)) & 1) != 0;
            }
            if (circuit.evaluate(pi) != flat.evaluate(pi)) {
                std::fprintf(stderr, "%s simulation disagrees with the AND image\n", job.name);
                return 1;
            }
        }
        satrar::analysis::FaultContext context(circuit.clone());
        satrar::rar::SatRarEngine engine(context);
        satrar::rar::SatRarOptions options;
        options.mode = satrar::rar::SatRarMode::SrarWire;
        engine.setOptions(options);
        const satrar::rar::RarVerifier verifier;
        std::size_t pins = 0;
        std::size_t alternatives = 0;
        std::size_t accepted = 0;
        for (const auto id : circuit.topologicalOrder()) {
            const auto& node = circuit.nodes()[id];
            if (!node.isLogic() || (job.maxPins != 0 && pins >= job.maxPins) || accepted >= job.maxVerified) {
                continue;
            }
            ++pins;
            for (std::uint8_t pin = 0; pin < node.inputLiterals().size() && accepted < job.maxVerified; ++pin) {
                for (const auto stuck : {satrar::analysis::StuckAt::Zero, satrar::analysis::StuckAt::One}) {
                    if (accepted >= job.maxVerified) {
                        break;
                    }
                    engine.setPinTarget({{id, pin}, stuck});
                    const auto found = engine.run();
                    for (const auto& alternative : found) {
                        if (accepted >= job.maxVerified) {
                            break;
                        }
                        ++alternatives;
                        const auto result = verifier.verify(circuit, alternative, 20);
                        if (result.acceptance != satrar::rar::RarAcceptance::Accepted) {
                            std::fprintf(stderr, "%s rejected pin v%u/%u sa%u: %s\n", job.name,
                                         circuit.nodes()[id].aagVar, static_cast<unsigned>(pin),
                                         static_cast<unsigned>(stuck), result.message.c_str());
                            return 1;
                        }
                        ++accepted;
                    }
                }
            }
        }
        std::fprintf(stderr, "%s gates=%zu verified=%zu accepted=%zu logic=%zu wires=%zu\n", job.name, pins,
                     alternatives, accepted, circuit.stats().logicGates, circuit.stats().wires);
        std::fflush(stderr);
        if (accepted == 0) {
            std::fprintf(stderr, "%s produced no verified alternative in the sample\n", job.name);
            return 1;
        }
    }
    std::fprintf(stderr, "test_bench_circuits: ok\n");
    return 0;
}
