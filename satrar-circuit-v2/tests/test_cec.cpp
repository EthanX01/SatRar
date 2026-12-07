#include "satrar/aig/AagParser.hpp"
#include "satrar/aig/BenchParser.hpp"
#include "satrar/analysis/FaultContext.hpp"
#include "satrar/rar/ExportAag.hpp"
#include "satrar/rar/RarVerifier.hpp"
#include "satrar/rar/SatRarEngine.hpp"
#include "satrar/sat/TempDirectory.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #cond);            \
            return 1;                                                                        \
        }                                                                                    \
    } while (0)

#ifndef _WIN32
namespace {

std::filesystem::path writeMockScript(const std::filesystem::path& path, const std::string& body,
                                      mode_t mode) {
    std::ofstream out(path, std::ios::binary);
    out << body;
    out.close();
    chmod(path.c_str(), mode);
    return path;
}

}  // namespace
#endif

int main() {
    const auto andCircuit = satrar::aig::BenchParser::parse(
        "INPUT(a)\nINPUT(b)\nOUTPUT(y)\ny = AND(a, b)\n");
    const auto orCircuit = satrar::aig::BenchParser::parse(
        "INPUT(a)\nINPUT(b)\nOUTPUT(y)\ny = OR(a, b)\n");
    const auto singleInput = satrar::aig::BenchParser::parse(
        "INPUT(a)\nOUTPUT(y)\ny = NOT(a)\n");

    const satrar::sat::TempDirectory temp;
    {
        const satrar::rar::EquivalenceChecker missing(temp.path() / "does-not-exist-abc");
        CHECK(!missing.available());
        const auto res = missing.check(andCircuit, andCircuit, 5);
        CHECK(res.verdict == satrar::rar::EquivalenceVerdict::BackendError);
        const auto mismatch = missing.check(andCircuit, singleInput, 5);
        CHECK(mismatch.verdict == satrar::rar::EquivalenceVerdict::InvalidInput);
    }

#ifndef _WIN32
    {
        const auto nonExec = writeMockScript(temp.path() / "non_exec_abc", "#!/bin/sh\nexit 0\n", 0600);
        const satrar::rar::EquivalenceChecker checker(nonExec);
        CHECK(checker.available());
        const auto res = checker.check(andCircuit, andCircuit, 5);
        CHECK(res.verdict == satrar::rar::EquivalenceVerdict::BackendError);
    }
    {
        const auto garbage = writeMockScript(
            temp.path() / "garbage_abc",
            "#!/bin/sh\necho 'SATRAR_BEGIN 0'\necho 'unexpected output'\necho 'SATRAR_END 0'\nexit 1\n",
            0700);
        const satrar::rar::EquivalenceChecker checker(garbage);
        const auto res = checker.check(andCircuit, andCircuit, 5);
        CHECK(res.verdict == satrar::rar::EquivalenceVerdict::BackendError);
    }
    {
        const auto badCex = writeMockScript(
            temp.path() / "bad_cex_abc",
            "#!/bin/sh\n"
            "echo 'SATRAR_BEGIN 0'\n"
            "echo 'Networks are NOT EQUIVALENT.'\n"
            "echo \"i0 = 1'h0 i1 = 1'h0\"\n"
            "echo 'SATRAR_END 0'\n",
            0700);
        const satrar::rar::EquivalenceChecker checker(badCex);
        const auto res = checker.check(andCircuit, orCircuit, 5);
        CHECK(res.verdict == satrar::rar::EquivalenceVerdict::BackendError);
        CHECK(res.message == "abc_cex_mismatch");
    }
    {
        const auto slow = writeMockScript(temp.path() / "slow_abc", "#!/bin/sh\nsleep 5\n", 0700);
        const satrar::rar::EquivalenceChecker checker(slow);
        const auto start = std::chrono::steady_clock::now();
        const auto res = checker.check(andCircuit, andCircuit, 10, start + std::chrono::milliseconds(150));
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
        CHECK(res.verdict == satrar::rar::EquivalenceVerdict::Timeout);
        CHECK(elapsedMs < 3000);
    }
#endif

    const satrar::rar::EquivalenceChecker abc;
    if (!abc.available()) {
        std::fprintf(stderr, "test_cec: skip, ABC unavailable\n");
        return 77;
    }

    {
        const auto expired = abc.check(andCircuit, andCircuit, 10,
                                       std::chrono::steady_clock::now() - std::chrono::milliseconds(1));
        CHECK(expired.verdict == satrar::rar::EquivalenceVerdict::Timeout);
    }

    {
        const auto eq = abc.check(andCircuit, andCircuit, 10);
        CHECK(eq.verdict == satrar::rar::EquivalenceVerdict::Equivalent);

        const auto neq = abc.check(andCircuit, orCircuit, 10);
        CHECK(neq.verdict == satrar::rar::EquivalenceVerdict::NotEquivalent);
        CHECK(neq.counterexampleReplayOk);
        CHECK(neq.differingOutput.has_value() && *neq.differingOutput == 0);
        CHECK(neq.counterexamplePi.size() == 2);
        CHECK(andCircuit.evaluate(neq.counterexamplePi) != orCircuit.evaluate(neq.counterexamplePi));

        const auto batch = abc.checkAll({{&andCircuit, &andCircuit}, {&andCircuit, &orCircuit}, {&orCircuit, &orCircuit}},
                                        10);
        CHECK(batch.size() == 3);
        CHECK(batch[0].verdict == satrar::rar::EquivalenceVerdict::Equivalent);
        CHECK(batch[1].verdict == satrar::rar::EquivalenceVerdict::NotEquivalent);
        CHECK(batch[1].counterexampleReplayOk);
        CHECK(batch[2].verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    }

    const auto path = std::filesystem::path(__FILE__).parent_path() / "fixtures/paper/fig1.aag";
    const auto circuit = satrar::aig::AagParser::parseFile(path.string());
    satrar::analysis::FaultContext context(circuit.clone());
    satrar::rar::SatRarEngine engine(context);
    satrar::rar::SatRarOptions options;
    options.mode = satrar::rar::SatRarMode::SrarWire;
    engine.setOptions(options);
    const auto g7 = circuit.findNodeByAigVar(13);
    engine.setPinTarget({{g7, 0}, satrar::analysis::StuckAt::One});
    const auto found = engine.run();
    CHECK(!found.empty());
    const satrar::rar::RarVerifier verifier;
    const auto verified = verifier.verifyAll(circuit, found, 10);
    CHECK(verified.size() == found.size());
    std::size_t accepted = 0;
    for (const auto& result : verified) {
        CHECK(result.acceptance == satrar::rar::RarAcceptance::Accepted);
        CHECK(result.addition.verdict == satrar::rar::EquivalenceVerdict::Equivalent);
        CHECK(result.removal && result.removal->verdict == satrar::rar::EquivalenceVerdict::Equivalent);
        ++accepted;
    }
    CHECK(accepted == found.size());
    const auto destination = std::filesystem::temp_directory_path() / "satrar-v2-fig1-rewritten.aag";
    satrar::rar::ExportOptions exportOptions;
    exportOptions.timeoutSeconds = 10;
    const auto published = satrar::rar::exportVerifiedAag(circuit, *verifier.verify(circuit, found.front(), 10).rewritten,
                                                          destination, exportOptions);
    CHECK(published.published);
    const auto reloaded = satrar::aig::AagParser::parseFile(destination.string());
    CHECK(reloaded.primaryInputIds().size() == circuit.primaryInputIds().size());
    std::filesystem::remove(destination);
    std::fprintf(stderr, "test_cec: ok accepted=%zu\n", accepted);
    return 0;
}
