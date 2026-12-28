// test_codegen_oracles.cpp — invariant checks over generated machine code.
//
// These are the "glitch detectors". Unlike the golden tests they do not care
// what the exact bytes are; they assert properties that must hold for *any*
// well-formed program. A violation is always a compiler defect, never an
// intended behaviour change.
//
//   O1  no unresolved leap placeholders survive emission
//   O2  each operand has a complete serialized relocation
//   O3  every relative branch target lands inside the emitted program
//   O4  reference slots are in range and do not overlap
//   O5  the machine-code buffer canary after the program is untouched
//   O6  emission is deterministic across repeated runs
//   O7  compiling a program twice in the same process yields identical output
//   O8  generated code contains no long runs of the 0xC3 fill byte
//   O9  the generated x64 epilogue restores saved registers and returns
//   O10 the DBM listing and machine code agree on entry and return

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "DBPLogger.h"
#include "ReferenceTracker.h"
#include "codegen/CodegenHarness.h"

namespace fs = std::filesystem;
using namespace dbp::codegen;

namespace {

std::string ReadFile(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

std::vector<fs::path> CollectGoldenCases()
{
    std::vector<fs::path> cases;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(GoldensDirectory(), ec)) {
        if (ec || !entry.is_regular_file()) {
            continue;
        }
        if (entry.path().extension() == ".dba") {
            cases.push_back(entry.path());
        }
    }
    std::sort(cases.begin(), cases.end());
    return cases;
}

class CodegenOracleTest : public ::testing::TestWithParam<fs::path> {
protected:
    static void SetUpTestSuite()
    {
        DBPLogger::Initialize("test_codegen_oracles.log");
        EnsureEnvironment();
    }
    static void TearDownTestSuite() { spdlog::shutdown(); }
};

// ---------------------------------------------------------------------------
// O1 — CLeapMarkerManager::WriteASMLineLeap() emits the literal string "0" as
// the placeholder label and patches it in WriteASMLeapMarkerEnd(). When the
// matching End call is missing (or targets an index that was never set) the
// placeholder survives silently and the generated branch points at offset 0.
// ---------------------------------------------------------------------------
TEST_P(CodegenOracleTest, NoUnresolvedLeapPlaceholders)
{
    const std::string caseName = GetParam().stem().string();
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;

    for (const auto& ref : snapshot.refs) {
        // A genuine immediate zero is possible, but a *branch* placeholder is
        // always a 4-byte rel32 slot. Narrow the check to those.
        if (ref.slotBytes == 4) {
            EXPECT_NE(ref.label, "0")
                << caseName << ": unresolved leap placeholder at MCB+" << ref.offset
                << " — WriteASMLeapMarkerEnd() was never called for this marker, "
                   "so the branch will jump to offset 0 at runtime.";
        }
    }
}

// ---------------------------------------------------------------------------
// O2: UpdateMCBRefData serializes fixups. Only CEXEBlock::RunProgram writes
// runtime addresses, so pre-link 0xff bytes do not indicate unresolved symbols.
TEST_P(CodegenOracleTest, EveryOperandHasAResolvedRelocation)
{
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;
    for (size_t i = 0; i < snapshot.refs.size(); ++i) {
        const auto& ref = snapshot.refs[i];
        SCOPED_TRACE(ref.label);
        const auto parsed = ParseReferenceLabel(ref.label);
        ASSERT_TRUE(parsed);
        const auto& fixup = snapshot.relocations[i];
        ASSERT_TRUE(ref.symbolOffset.has_value());
        EXPECT_EQ(fixup.index, *ref.symbolOffset);
        EXPECT_EQ(fixup.offset, ref.offset);
        EXPECT_EQ(fixup.width, ref.slotBytes);
        EXPECT_EQ(fixup.relEnd, ref.relEnd);
        EXPECT_EQ(fixup.kind, static_cast<std::uint32_t>(parsed->kind));
        switch (parsed->kind) {
        case ReferenceKind::Variable:
            EXPECT_LT(fixup.index, snapshot.varSpaceSize);
            break;
        case ReferenceKind::CodeLabel:
            EXPECT_LT(fixup.index, snapshot.bytes.size());
            break;
        case ReferenceKind::DataLabel:
            EXPECT_LE(fixup.index, UINT32_MAX);
            break;
        default:
            EXPECT_EQ(fixup.index, parsed->index);
        }
    }
}

// O3 uses resolved code offsets, never RIP-relative data or immediate slots.
TEST_P(CodegenOracleTest, RelativeBranchTargetsStayInsideProgram)
{
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;
    for (const auto& fixup : snapshot.relocations) {
        if (fixup.kind != static_cast<std::uint32_t>(ReferenceKind::CodeLabel))
            continue;
        EXPECT_EQ(fixup.width, 4u);
        const auto end = fixup.relEnd ? fixup.relEnd : fixup.offset + fixup.width;
        EXPECT_LE(end, snapshot.bytes.size());
        EXPECT_LT(fixup.index, snapshot.bytes.size());
        const auto displacement = static_cast<std::int64_t>(fixup.index) - end;
        EXPECT_GE(displacement, INT32_MIN);
        EXPECT_LE(displacement, INT32_MAX);
    }
}

// ---------------------------------------------------------------------------
// O4 — Reference records must describe slots that exist and must not overlap;
// overlapping slots mean two patches fight over the same bytes.
// ---------------------------------------------------------------------------
TEST_P(CodegenOracleTest, ReferenceSlotsAreInRangeAndDisjoint)
{
    const std::string caseName = GetParam().stem().string();
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;

    std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;
    for (const auto& ref : snapshot.refs) {
        EXPECT_LE(static_cast<std::uint64_t>(ref.offset) + ref.slotBytes, snapshot.bytes.size())
            << caseName << ": reference at MCB+" << ref.offset << " (+" << ref.slotBytes
            << ") runs past the emitted program (" << snapshot.bytes.size() << " bytes)";
        EXPECT_TRUE(ref.slotBytes == 1 || ref.slotBytes == 2 || ref.slotBytes == 4 ||
                    ref.slotBytes == 8)
            << caseName << ": implausible operand slot width " << ref.slotBytes
            << " at MCB+" << ref.offset;
        spans.emplace_back(ref.offset, ref.offset + ref.slotBytes);
    }

    std::sort(spans.begin(), spans.end());
    for (std::size_t i = 1; i < spans.size(); ++i) {
        EXPECT_GE(spans[i].first, spans[i - 1].second)
            << caseName << ": reference slots overlap at MCB+" << spans[i].first
            << " (previous slot ends at " << spans[i - 1].second << ")";
    }
}

// ---------------------------------------------------------------------------
// O5 — The machine-code buffer is filled with 0xC3 by
// CMachineCodeBuffer::Initialize(). The 64 bytes following the emitted program
// are therefore a canary: if they changed, something wrote past the cursor.
// ---------------------------------------------------------------------------
TEST_P(CodegenOracleTest, MachineCodeBufferCanaryIsUntouched)
{
    const std::string caseName = GetParam().stem().string();
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;

    ASSERT_LE(snapshot.bytes.size(), snapshot.capacity)
        << caseName << ": emitted " << snapshot.bytes.size()
        << " bytes into a buffer of only " << snapshot.capacity;

    ASSERT_EQ(snapshot.guardBytes.size(), 64u) << "Incomplete guard after " << caseName;
    for (std::size_t i = 0; i < snapshot.guardBytes.size(); ++i) {
        EXPECT_EQ(snapshot.guardBytes[i], 0xC3u)
            << caseName << ": canary byte " << i << " after the emitted program is 0x"
            << std::hex << static_cast<int>(snapshot.guardBytes[i])
            << " instead of 0xC3 — emission wrote past the write cursor.";
    }
}

// ---------------------------------------------------------------------------
// O6 — Determinism. The same source must produce byte-identical output every
// time; any dependence on uninitialized memory, iteration order of a hash
// container, or residual global state shows up here.
// ---------------------------------------------------------------------------
TEST_P(CodegenOracleTest, EmissionIsDeterministic)
{
    const std::string caseName = GetParam().stem().string();
    const std::string source = ReadFile(GetParam());

    const Snapshot first = CompileSnippet(source);
    const Snapshot second = CompileSnippet(source);
    const Snapshot third = CompileSnippet(source);

    ASSERT_TRUE(first.compiledCleanly());
    ASSERT_TRUE(second.compiledCleanly());
    ASSERT_TRUE(third.compiledCleanly());
    const std::string a = Fingerprint(first);
    const std::string b = Fingerprint(second);
    const std::string c = Fingerprint(third);

    EXPECT_EQ(a, b) << caseName << ": run 2 diverged from run 1";
    EXPECT_EQ(a, c) << caseName << ": run 3 diverged from run 1";
    EXPECT_EQ(first.bytes, second.bytes)
        << caseName << ": machine code is not reproducible across runs";
}

// ---------------------------------------------------------------------------
// O7 — Global-state leakage. Compiling a different program in between must not
// change the first program's output. CompilerContext::Cleanup() deliberately
// keeps g_pInstructionTable alive across contexts, so this is a real risk.
// ---------------------------------------------------------------------------
TEST(CodegenOracleGlobalState, InterleavedCompilationDoesNotLeakState)
{
    DBPLogger::Initialize("test_codegen_oracles.log");
    EnsureEnvironment();

    const std::string programA = "a = 1\r\nwhile a < 5\r\n  a = a + 1\r\nendwhile\r\nend\r\n";
    const std::string programB =
        "type T\r\n  x as integer\r\nendtype\r\nt as T\r\nt.x = 3\r\nend\r\n";

    const Snapshot a1 = CompileSnippet(programA);
    const Snapshot b1 = CompileSnippet(programB);
    const Snapshot a2 = CompileSnippet(programA);

    ASSERT_TRUE(a1.compiledCleanly());
    ASSERT_TRUE(b1.compiledCleanly());
    ASSERT_TRUE(a2.compiledCleanly());
    EXPECT_EQ(Fingerprint(a1), Fingerprint(a2))
        << "compiling an unrelated program changed program A's output — global "
           "compiler state leaked between compilations";
    EXPECT_EQ(a1.bytes, a2.bytes) << "program A's machine code changed after an "
                                     "unrelated compilation";
    EXPECT_NE(Fingerprint(a1), Fingerprint(b1)) << "A and B should differ (sanity check)";

    spdlog::shutdown();
}

// ---------------------------------------------------------------------------
// O8 — Long runs of 0xC3 inside the program body are the signature of an
// emission gap: the generator advanced the write cursor without filling it.
// A handful of padding bytes is legitimate (alignment); a long run is not.
// ---------------------------------------------------------------------------
TEST_P(CodegenOracleTest, NoLongRunsOfFillBytesInsideProgram)
{
    const std::string caseName = GetParam().stem().string();
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;

    std::uint32_t run = 0;
    std::uint32_t worst = 0;
    std::size_t worstAt = 0;
    for (std::size_t i = 0; i < snapshot.bytes.size(); ++i) {
        if (snapshot.bytes[i] == 0xC3) {
            ++run;
            if (run > worst) {
                worst = run;
                worstAt = i + 1 - run;
            }
        } else {
            run = 0;
        }
    }
    EXPECT_LE(worst, 16u)
        << caseName << ": found a run of " << worst
        << " 0xC3 bytes starting at MCB+" << worstAt
        << " — possible emission gap inside the generated program";
}

// ---------------------------------------------------------------------------
// O9 — A bare 0xC3 is also the buffer fill byte. Check the x64 POP sequence
// together with RET so an unfilled tail cannot masquerade as the epilogue.
// ---------------------------------------------------------------------------
TEST_P(CodegenOracleTest, RestoresRegistersAndReturnsAtProgramEnd)
{
    const std::string caseName = GetParam().stem().string();
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;

    const std::vector<std::uint8_t> epilogue = {
        0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, // R15 through R12
        0x5e, 0x5f, 0x5d, 0x5b, 0xc3                     // RSI, RDI, RBP, RBX, RET
    };
    ASSERT_GE(snapshot.bytes.size(), epilogue.size());
    EXPECT_TRUE(std::equal(epilogue.rbegin(), epilogue.rend(), snapshot.bytes.rbegin()))
        << caseName << ": missing or truncated x64 epilogue";

    // Every recorded operand slot must be fully contained in the program; a
    // slot that straddles the end means the last instruction was cut short.
    for (const auto& ref : snapshot.refs) {
        EXPECT_LE(static_cast<std::uint64_t>(ref.offset) + ref.slotBytes, snapshot.bytes.size())
            << caseName << ": operand slot at MCB+" << ref.offset << " (+" << ref.slotBytes
            << ") extends past the end of the program — truncated emission";
    }
}

// ---------------------------------------------------------------------------
// O10 — DBM includes source annotations. Compare the first and last actual
// instructions with their encodings independently of listing line counts.
// ---------------------------------------------------------------------------
TEST_P(CodegenOracleTest, ListingAndByteStreamAreConsistent)
{
    const std::string caseName = GetParam().stem().string();
    const auto source = ReadFile(GetParam());
    ASSERT_FALSE(source.empty());
    const Snapshot snapshot = CompileSnippet(source);
    ASSERT_TRUE(snapshot.compiledCleanly()) << snapshot.stage << snapshot.errorMessage;

    ASSERT_GT(snapshot.instructionCount, 0u);
    std::istringstream lines(snapshot.listing);
    std::string line, first, last;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        unsigned sourceLine;
        std::string opcode, operand;
        if (!(fields >> sourceLine >> opcode) || opcode == "LINE") continue;
        if (first.empty()) {
            fields >> operand;
            first = opcode + " " + operand;
        }
        last = opcode;
    }
    EXPECT_EQ(first, "PUSH RBX");
    EXPECT_EQ(snapshot.bytes.front(), 0x53u);
    EXPECT_EQ(last, "RET");
    EXPECT_EQ(snapshot.bytes.back(), 0xc3u);
    EXPECT_LE(snapshot.refs.size(), snapshot.bytes.size() / 4 + 1)
        << caseName << ": more reference records than the program can physically hold";
}

INSTANTIATE_TEST_SUITE_P(
    CodegenOracles,
    CodegenOracleTest,
    ::testing::ValuesIn(CollectGoldenCases()),
    [](const ::testing::TestParamInfo<fs::path>& info) {
        return info.param.stem().string();
    });

} // namespace
