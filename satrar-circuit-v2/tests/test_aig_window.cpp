#include "satrar/aig/AagParser.hpp"
#include "satrar/rar/EquivalenceChecker.hpp"
#include "satrar/sat/TempDirectory.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #cond);            \
            return 1;                                                                        \
        }                                                                                    \
    } while (0)

namespace {

int runCmd(const std::string& cmd) {
    return std::system(cmd.c_str());
}

std::string readText(const std::filesystem::path& p) {
    std::ifstream in(p);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
    const std::string tool = SATRAR_AIG_WINDOW_EXE;
    const satrar::sat::TempDirectory temp;
    const auto dir = temp.path();

    // Build a non-trivial sequential .aag circuit with 4 PIs, 3 Latches (with init 0, 1, and omitted), 2 POs, 14 ANDs
    // Includes reconvergent fanout, inverted edges, and latch feedback across combinational cones!
    const auto origAag = dir / "seq_orig.aag";
    {
        std::ofstream out(origAag);
        out << "aag 21 4 3 2 14\n"
            << "2\n4\n6\n8\n"
            << "10 38 0\n"
            << "12 40 1\n"
            << "14 42\n"
            << "36\n43\n"
            << "16 2 4\n"
            << "18 4 6\n"
            << "20 6 8\n"
            << "22 10 12\n"
            << "24 16 19\n"
            << "26 18 21\n"
            << "28 20 22\n"
            << "30 24 27\n"
            << "32 26 29\n"
            << "34 25 28\n"
            << "36 30 33\n"
            << "38 32 34\n"
            << "40 31 35\n"
            << "42 36 14\n"
            << "i0 x0\ni1 x1\ni2 x2\ni3 x3\n"
            << "l0 q0\nl1 q1\nl2 q2\n"
            << "o0 y0\no1 y1\n";
    }

    // 1. Test fingerprint: identical circuit has Jaccard distance 0.000000
    const auto copyAag = dir / "seq_copy.aag";
    std::filesystem::copy_file(origAag, copyAag);
    const auto fpJson = dir / "fp.json";
    CHECK(runCmd("\"" + tool + "\" fingerprint \"" + origAag.string() + "\" \"" + copyAag.string() +
                 "\" > \"" + fpJson.string() + "\"") == 0);
    const std::string fpText = readText(fpJson);
    CHECK(fpText.find("[0.000000, 0.000000]") != std::string::npos);

    // 2. Test topological extract (shift=0.0 and shift=0.5) + identity stitch + latch/symbol preservation
    for (const char* shift : {"0.0", "0.5"}) {
        const auto wdir = dir / (std::string("wins_topo_") + shift);
        const auto extJson = dir / (std::string("ext_topo_") + shift + ".json");
        CHECK(runCmd("\"" + tool + "\" extract --input \"" + origAag.string() + "\" --out-dir \"" +
                     wdir.string() + "\" --mode topo --window-size 7 --shift " + shift +
                     " > \"" + extJson.string() + "\"") == 0);
        const auto win0 = wdir / "win_00.aag";
        const auto man0 = wdir / "win_00.win.json";
        CHECK(std::filesystem::exists(win0));
        CHECK(std::filesystem::exists(man0));

        const auto stitched = dir / (std::string("stitched_topo_") + shift + ".aag");
        CHECK(runCmd("\"" + tool + "\" stitch --global \"" + origAag.string() + "\" --manifest \"" +
                     man0.string() + "\" --opt-win \"" + win0.string() + "\" --output \"" +
                     stitched.string() + "\" > /dev/null") == 0);
        CHECK(std::filesystem::exists(stitched));

        // Verify exact sequential boundary preservation via AagParser
        const auto cOrig = satrar::aig::AagParser::parseFile(origAag.string());
        const auto cStit = satrar::aig::AagParser::parseFile(stitched.string());
        CHECK(cOrig.primaryInputIds().size() == cStit.primaryInputIds().size());
        CHECK(cOrig.primaryOutputs().size() == cStit.primaryOutputs().size());
        CHECK(cOrig.aigerBoundary().latches.size() == cStit.aigerBoundary().latches.size());
        CHECK(cStit.aigerBoundary().latches.size() == 3);
        CHECK(cStit.aigerBoundary().latches[0].init == satrar::aig::AigerLatchInit::Zero);
        CHECK(cStit.aigerBoundary().latches[1].init == satrar::aig::AigerLatchInit::One);

        // Verify formal equivalence via ABC &cec if available
        satrar::rar::EquivalenceChecker checker;
        if (checker.available()) {
            const auto eq = checker.check(cOrig, cStit, 10);
            CHECK(eq.verdict == satrar::rar::EquivalenceVerdict::Equivalent);
        }
    }

    // 3. Test SAT-guided extract with hotspot scores + convex closure + stitch + ABC &cec
    const auto hsPath = dir / "hotspots.tsv";
    {
        std::ofstream hs(hsPath);
        hs << "aag_var\tmffc_size\tfanout\treconvergent\tzero_hits\tpos_hits\n";
        for (int v = 8; v <= 21; ++v) {
            hs << v << '\t' << (v % 5 + 1) << '\t' << 2 << '\t' << (v >= 14 ? 4 : 1) << '\t'
               << (v == 15 ? 5 : 0) << '\t' << (v == 18 ? 3 : 0) << '\n';
        }
    }
    const auto satDir = dir / "wins_sat";
    CHECK(runCmd("\"" + tool + "\" extract --input \"" + origAag.string() + "\" --out-dir \"" +
                 satDir.string() + "\" --mode sat-guided --scores \"" + hsPath.string() +
                 "\" --window-size 8 --max-windows 2 > /dev/null") == 0);
    CHECK(std::filesystem::exists(satDir / "win_00.aag"));
    const auto satStitched = dir / "stitched_sat.aag";
    CHECK(runCmd("\"" + tool + "\" stitch --global \"" + origAag.string() + "\" --manifest \"" +
                 (satDir / "win_00.win.json").string() + "\" --opt-win \"" +
                 (satDir / "win_00.aag").string() + "\" --output \"" +
                 satStitched.string() + "\" > /dev/null") == 0);
    {
        const auto cOrig = satrar::aig::AagParser::parseFile(origAag.string());
        const auto cSat = satrar::aig::AagParser::parseFile(satStitched.string());
        satrar::rar::EquivalenceChecker checker;
        if (checker.available()) {
            const auto eq = checker.check(cOrig, cSat, 10);
            CHECK(eq.verdict == satrar::rar::EquivalenceVerdict::Equivalent);
        }
    }

    std::printf("PASS test_aig_window (fingerprint + topo/shift + sat-guided convex extract/stitch + CEC)\n");
    return 0;
}
