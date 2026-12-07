#include "satrar/aig/BenchParser.hpp"
#include "satrar/analysis/FaultContext.hpp"
#include "satrar/rar/RarVerifier.hpp"
#include "satrar/rar/SatRarEngine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

double processCpuSeconds() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return 0;
    }
    ULARGE_INTEGER k, u;
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    return static_cast<double>(k.QuadPart + u.QuadPart) / 1e7;
#else
    return 0;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    const char* names[] = {"c432", "c499", "c3540", "c6288", "c7552"};
    const std::vector<std::string> selected(argv + 1, argv + argc);
    const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                      "satrar-cpp/benchmarks/inputs/iscas85";
    const auto outDir = std::filesystem::path(__FILE__).parent_path().parent_path() / "results/c_suite";
    std::filesystem::create_directories(outDir);
    std::ofstream table(outDir / "summary.tsv");
    table << "circuit\twires\tlogic\tgates_seen\ttar\talt\taccepted\trejected\tunverified\t"
             "clock_s\tcpu_s\tsearch_s\tcec_s\n";
    table.flush();

    for (const char* name : names) {
        if (!selected.empty() &&
            std::find(selected.begin(), selected.end(), name) == selected.end()) {
            continue;
        }
        const auto path = root / (std::string(name) + ".bench");
        std::cerr << name << " loading " << path.string() << '\n';
        const auto circuit = satrar::aig::BenchParser::parseFile(path.string());
        satrar::analysis::FaultContext context(circuit.clone());
        satrar::rar::SatRarEngine engine(context);
        satrar::rar::SatRarOptions options;
        options.mode = satrar::rar::SatRarMode::SrarWire;
        options.maxTrials = 1000000;
        engine.setOptions(options);
        const satrar::rar::RarVerifier verifier;

        const auto wallStart = std::chrono::steady_clock::now();
        const auto cpuStart = processCpuSeconds();
        double search = 0;
        double cec = 0;
        std::size_t gates = 0;
        std::size_t tar = 0;
        std::size_t alt = 0;
        std::size_t accepted = 0;
        std::size_t rejected = 0;
        std::size_t unverified = 0;
        bool failed = false;
        struct Pending {
            satrar::rar::Alternative alternative;
            std::uint32_t variable = 0;
            int pin = 0;
            int stuck = 0;
            const char* kind = "";
        };
        std::vector<Pending> pending;
        const auto flush = [&] {
            if (pending.empty()) return;
            std::vector<satrar::rar::Alternative> batch;
            batch.reserve(pending.size());
            for (const auto& item : pending) batch.push_back(item.alternative);
            const auto checked = verifier.verifyAll(circuit, batch, 30);
            for (std::size_t index = 0; index < checked.size(); ++index) {
                const auto& result = checked[index];
                cec += result.verifySeconds;
                if (result.acceptance == satrar::rar::RarAcceptance::Accepted) {
                    ++accepted;
                } else if (result.acceptance == satrar::rar::RarAcceptance::Rejected) {
                    ++rejected;
                    const auto& item = pending[index];
                    std::cerr << name << " REJECT v" << item.variable << " pin=" << item.pin << " sa" << item.stuck
                              << " kind=" << item.kind
                              << " key=" << satrar::rar::canonicalKey(circuit, item.alternative)
                              << " stage=" << satrar::rar::rarStageName(result.failedStage) << " " << result.message
                              << '\n';
                    failed = true;
                } else {
                    ++unverified;
                    const auto& item = pending[index];
                    std::cerr << name << " UNVERIFIED v" << item.variable << " pin=" << item.pin << " sa" << item.stuck
                              << " " << result.message << '\n';
                }
            }
            pending.clear();
        };

        for (const auto id : circuit.topologicalOrder()) {
            const auto& node = circuit.nodes()[id];
            if (!node.isLogic()) {
                continue;
            }
            ++gates;
            for (std::uint8_t pin = 0; pin < node.inputLiterals().size(); ++pin) {
                bool pinCounted = false;
                for (const auto stuck : {satrar::analysis::StuckAt::Zero, satrar::analysis::StuckAt::One}) {
                    engine.setPinTarget({{id, pin}, stuck});
                    const auto searchStart = std::chrono::steady_clock::now();
                    const auto found = engine.run();
                    search += std::chrono::duration<double>(std::chrono::steady_clock::now() - searchStart).count();
                    if (!found.empty() && !pinCounted) {
                        ++tar;
                        pinCounted = true;
                    }
                    for (const auto& alternative : found) {
                        ++alt;
                        pending.push_back({alternative, node.aagVar, static_cast<int>(pin), static_cast<int>(stuck),
                                           satrar::aig::gateKindName(node.gateKind())});
                        if (pending.size() >= 64) flush();
                    }
                    if (failed) {
                        break;
                    }
                }
                if (failed) {
                    break;
                }
            }
            if (gates % 50 == 0) {
                std::cerr << name << " gates=" << gates << " alt=" << alt << " accepted=" << accepted
                          << " search=" << search << " cec=" << cec << '\n';
            }
            if (failed) {
                break;
            }
        }
        if (!failed) flush();

        const double clock =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
        const double cpu = processCpuSeconds() - cpuStart;
        table << name << '\t' << circuit.stats().wires << '\t' << circuit.stats().logicGates << '\t' << gates << '\t'
              << tar << '\t' << alt << '\t' << accepted << '\t' << rejected << '\t' << unverified << '\t' << clock
              << '\t' << cpu << '\t' << search << '\t' << cec << '\n';
        table.flush();
        std::cerr << name << " done clock=" << clock << " cpu=" << cpu << " search=" << search << " cec=" << cec
                  << " alt=" << alt << " accepted=" << accepted << " rejected=" << rejected
                  << " unverified=" << unverified << '\n';
        if (failed) {
            return 1;
        }
    }
    std::cerr << "bench_c_suite: ok\n";
    return 0;
}
