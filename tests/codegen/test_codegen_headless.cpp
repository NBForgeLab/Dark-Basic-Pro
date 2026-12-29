// test_codegen_headless.cpp — unattended ("headless") soak and hygiene checks.
//
// The in-process suite is deliberately hostile to itself: it compiles the same
// programs hundreds of times, watches the CRT heap and the OS handle count for
// growth, and asserts that every compilation is reproducible. Legacy code with
// process-global state leaks in exactly these three ways, and this is the layer
// that surfaces it without needing an external sanitizer build.
//
// Run the ASan / UBSan presets (windows-x64-asan / windows-x64-ubsan) to get
// the same corpus checked with real instrumentation.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/allocator_interface.h>
#endif

#ifdef _MSC_VER
// windows.h must precede psapi.h: the latter relies on types (DWORD, SIZE_T)
// defined by the former, and including it first makes PROCESS_MEMORY_COUNTERS
// parse correctly instead of emitting "unknown override specifier" errors.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#endif

#include "DBPLogger.h"
#include "codegen/CodegenHarness.h"

using namespace dbp::codegen;

namespace {

#ifdef _MSC_VER
#if !defined(__SANITIZE_ADDRESS__)
std::size_t CurrentWorkingSetBytes()
{
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        return static_cast<std::size_t>(counters.WorkingSetSize);
    }
    return 0;
}
#endif

DWORD CurrentHandleCount()
{
    DWORD count = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &count)) {
        return count;
    }
    return 0;
}
#endif

const char* const kSoakProgram =
    "type Point\r\n"
    "  x as integer\r\n"
    "  y as integer\r\n"
    "endtype\r\n"
    "dim grid(10) as Point\r\n"
    "total = 0\r\n"
    "for i = 0 to 10\r\n"
    "  grid(i).x = i * 2\r\n"
    "  grid(i).y = i + 1\r\n"
    "  if grid(i).x > 8\r\n"
    "    total = total + grid(i).y\r\n"
    "  endif\r\n"
    "next i\r\n"
    "while total < 100\r\n"
    "  total = total + 1\r\n"
    "endwhile\r\n"
    "s$ = \"done\" + str$(total)\r\n"
    "gosub Report\r\n"
    "end\r\n"
    "\r\n"
    "Report:\r\n"
    "  r = total\r\n"
    "return\r\n";

Snapshot CompileSoakProgram()
{
    Options options;
    options.pluginFiles.emplace_back("DBProTextDebug.dll"); // STR$
    auto snapshot = CompileSnippet(kSoakProgram, options);
    EXPECT_TRUE(snapshot.compiledCleanly())
        << snapshot.stage << ": " << snapshot.errorMessage;
    return snapshot;
}

class CodegenHeadlessTest : public ::testing::Test {
protected:
    static void SetUpTestSuite()
    {
        DBPLogger::Initialize("test_codegen_headless.log");
        EnsureEnvironment();
    }
    static void TearDownTestSuite() { spdlog::shutdown(); }
};

// ---------------------------------------------------------------------------
TEST_F(CodegenHeadlessTest, SoakInputCompilesCleanly)
{
    const auto snapshot = CompileSoakProgram();
    ASSERT_TRUE(snapshot.parsed) << snapshot.errorMessage;
    ASSERT_TRUE(snapshot.emitted);
    ASSERT_TRUE(snapshot.relocated) << snapshot.errorMessage;
    EXPECT_FALSE(snapshot.hasError);
}

// _CrtMemCheckpoint is a no-op in Release. Walk live allocations on
// the process heap instead; do no logging or allocation while it is locked.
#ifdef _MSC_VER
std::size_t LiveHeapBytes()
{
    HANDLE heap = GetProcessHeap();
    if (!HeapLock(heap)) return 0;
    PROCESS_HEAP_ENTRY entry{};
    std::size_t total = 0;
    while (HeapWalk(heap, &entry)) {
        if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) total += entry.cbData;
    }
    const DWORD status = GetLastError();
    HeapUnlock(heap);
    return status == ERROR_NO_MORE_ITEMS ? total : 0;
}
#endif

TEST_F(CodegenHeadlessTest, RepeatedCompilationDoesNotLeakHeap)
{
#ifdef _MSC_VER
    for (int i = 0; i < 12; ++i) CompileSoakProgram();
    const auto before = LiveHeapBytes();
    ASSERT_GT(before, 0u);
    for (int i = 0; i < 80; ++i) CompileSoakProgram();
    const auto after = LiveHeapBytes();
    ASSERT_GT(after, 0u);
    EXPECT_LT(after, before + 4096u);
#else
    GTEST_SKIP() << "HeapWalk requires Windows";
#endif
}

// ---------------------------------------------------------------------------
// File handles / file mappings opened during compilation must be released.
// CDebuggerInterface creates a shared-memory mapping and CError may open the
// error database; either one leaking is invisible until a long build session
// runs out of handles.
// ---------------------------------------------------------------------------
TEST_F(CodegenHeadlessTest, RepeatedCompilationDoesNotLeakHandles)
{
#ifdef _MSC_VER
    constexpr int kWarmup = 12;
    constexpr int kMeasured = 60;

    for (int i = 0; i < kWarmup; ++i) {
        (void)CompileSoakProgram();
    }

    const DWORD before = CurrentHandleCount();
    for (int i = 0; i < kMeasured; ++i) {
        (void)CompileSoakProgram();
    }
    const DWORD after = CurrentHandleCount();

    ASSERT_GT(before, 0u);
    ASSERT_GT(after, 0u);
    EXPECT_LE(after, before + 8)
        << "handle count grew from " << before << " to " << after << " over "
        << kMeasured << " compilations — a kernel object is being leaked.";
#else
    GTEST_SKIP() << "handle counting is Windows-only";
#endif
}

// ---------------------------------------------------------------------------
// The native working set catches growth across the whole process. Under
// AddressSanitizer, its quarantine deliberately retains freed blocks.
// Measure live bytes in the sanitizer allocator for that build.
// ---------------------------------------------------------------------------
TEST_F(CodegenHeadlessTest, CompilationMemoryStaysBoundedAcrossSoak)
{
#ifdef _MSC_VER
    constexpr int kWarmup = 10;
    constexpr int kMeasured = 60;

    for (int i = 0; i < kWarmup; ++i) {
        (void)CompileSoakProgram();
    }

#if defined(__SANITIZE_ADDRESS__)
    const auto measure = __sanitizer_get_current_allocated_bytes;
    constexpr auto metric = "ASan live allocations";
#else
    const auto measure = CurrentWorkingSetBytes;
    constexpr auto metric = "working set";
#endif
    const std::size_t before = measure();
    for (int i = 0; i < kMeasured; ++i) {
        (void)CompileSoakProgram();
    }
    const std::size_t after = measure();
    RecordProperty("bytes_before_soak", std::to_string(before));
    RecordProperty("bytes_after_soak", std::to_string(after));

    // 8 MB of slack absorbs allocator arena growth; a real per-compile leak
    // over 60 runs is far larger.
    ASSERT_GT(before, 0u);
    ASSERT_GT(after, 0u);
    EXPECT_LT(after, before + (8u * 1024u * 1024u))
        << metric << " grew from " << (before / 1024) << " KB to " << (after / 1024)
        << " KB over " << kMeasured << " compilations.";
#else
    GTEST_SKIP() << "working-set measurement is Windows-only";
#endif
}

// ---------------------------------------------------------------------------
// Soak with varied programs: guarantees the compiler survives being driven
// through every construct repeatedly in one process without degrading.
// ---------------------------------------------------------------------------
TEST_F(CodegenHeadlessTest, MixedProgramSoakRemainsStable)
{
    const std::vector<std::string> programs = {
        "a = 1\r\nend\r\n",
        "a# = 1.5 * 2.0\r\nend\r\n",
        "dim a(5)\r\na(1) = 2\r\nundim a()\r\nend\r\n",
        "for i = 1 to 3\r\n  j = j + i\r\nnext i\r\nend\r\n",
        "select 2\r\n  case 1\r\n    r = 1\r\n  endcase\r\n  case default\r\n    r = 0\r\n  endcase\r\nendselect\r\nend\r\n",
        "s$ = \"x\" + \"y\"\r\nend\r\n",
        "gosub L\r\nend\r\n\r\nL:\r\n  a = 1\r\nreturn\r\n",
        "r = F(2)\r\nend\r\n\r\nfunction F(n)\r\n  result = n * 2\r\nendfunction result\r\n",
    };

    // Baseline fingerprints from a clean pass.
    std::vector<std::string> baseline;
    for (const auto& program : programs) {
        const auto snapshot = CompileSnippet(program);
        ASSERT_TRUE(snapshot.parsed) << program << snapshot.errorMessage;
        ASSERT_TRUE(snapshot.relocated) << program << snapshot.errorMessage;
        ASSERT_FALSE(snapshot.hasError) << snapshot.errorMessage;
        baseline.push_back(Fingerprint(snapshot));
    }

    // Soak: drive every program repeatedly, interleaved.
    for (int round = 0; round < 12; ++round) {
        for (const auto& program : programs) {
            const Snapshot snapshot = CompileSnippet(program);
            ASSERT_TRUE(snapshot.parsed && snapshot.emitted && snapshot.relocated && !snapshot.hasError)
                << "round " << round << " failed to emit for: " << program;
        }
    }

    // Output must be byte-identical to the baseline after the soak.
    for (std::size_t i = 0; i < programs.size(); ++i) {
        EXPECT_EQ(baseline[i], Fingerprint(CompileSnippet(programs[i])))
            << "program " << i << " produced different code after the soak:\n"
            << programs[i];
    }
}

// ---------------------------------------------------------------------------
// The compiler must never let an exception escape into the test runner. The
// harness is noexcept-free on purpose: if a std::bad_alloc or std::out_of_range
// escapes from the emission path, this test is where it is caught.
// ---------------------------------------------------------------------------
TEST_F(CodegenHeadlessTest, CompilationNeverThrows)
{
    const std::vector<std::string> programs = {
        "",
        "a = 1\r\nend\r\n",
        "dim a(10)\r\na(1) = 1\r\nend\r\n",
        "this is not valid basic at all\r\n",
        "type T\r\nendtype\r\nend\r\n",
        std::string("a$ = \"") + std::string(70000, 'q') + "\"\r\nend\r\n",
    };

    for (const auto& program : programs) {
        EXPECT_NO_THROW({ (void)CompileSnippet(program); })
            << "an exception escaped the compiler for input: " << program.substr(0, 64);
    }
}

// ---------------------------------------------------------------------------
// Timing guard: a regression that turns a linear pass into quadratic behaviour
// shows up here long before it becomes a timeout in CI.
// ---------------------------------------------------------------------------
TEST_F(CodegenHeadlessTest, CompilationTimeIsSane)
{
    // Warm up.
    for (int i = 0; i < 5; ++i) {
        (void)CompileSoakProgram();
    }

    double total = 0.0;
    constexpr int kRuns = 20;
    for (int i = 0; i < kRuns; ++i) {
        total += CompileSoakProgram().elapsedMs;
    }
    const double average = total / kRuns;

    EXPECT_LT(average, 2000.0)
        << "average compile took " << average << " ms — unexpected slow path in codegen";
    RecordProperty("average_compile_ms", std::to_string(average));
}

} // namespace
