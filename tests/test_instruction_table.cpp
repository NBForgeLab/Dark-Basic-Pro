#include <gtest/gtest.h>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include <windows.h>
#include "DBPLogger.h"
#include "Str.h"
#include "Statement.h"
#include "StatementList.h"
#include "StructTable.h"
#include "VarTable.h"
#include "InstructionTable.h"
#include "InstructionTableEntry.h"
#include "DbpPluginAbi.h"
#include "Error.h"
#include "ASMWriter.h"

#include "CompilerContext.h"

// Declare compiler global pointers defined in dbp_compiler_lib
extern CStructTable*      g_pStructTable;
extern CStatementList*    g_pStatementList;
extern CVarTable*         g_pVarTable;
extern CInstructionTable* g_pInstructionTable;
extern ICodeGenerator*    g_pASMWriter;
extern CError*            g_pErrorReport;

// Characterization suite for CInstructionTable command registration. Each test
// drives a public registration/lookup path (AddCommand, AddUniqueCommand,
// TurnStringIntoCommand, AddUserFunction) that owns heap CStr / CInstructionTableEntry
// temporaries, pinning the observable "command becomes findable / malformed input is
// rejected" contract before the RAII conversion of InstructionTable.cpp.
class InstructionTableTest : public ::testing::Test {
protected:
    CompilerContext* m_pContext;

    void SetUp() override {
        DBPLogger::Initialize("test_instruction_table.log");

        m_pContext = new CompilerContext();
        m_pContext->Initialize();
        g_pStructTable->SetStructDefaults();

        // Populate the internal instruction database so the map-backed
        // registration and lookup paths are fully initialized.
        g_pInstructionTable->SetInternalInstructionDatabase();

        // Same backend bootstrap as the other compiler-lib characterization suites.
        char dummyProg[] = "";
        g_pStatementList->MakeStatements(dummyProg, 0);
        ASSERT_TRUE(g_pASMWriter->CreateASMHeader());
    }

    void TearDown() override {
        if (m_pContext) {
            m_pContext->Cleanup();
            delete m_pContext;
            m_pContext = nullptr;
        }
        spdlog::shutdown();
    }
};

// AddCommand registers a command that becomes findable by its exact name and
// parameter-type signature; a mismatched signature or unknown name is not found.
TEST_F(InstructionTableTest, AddCommandBecomesFindableByNameAndParams) {
    char name[]   = "MYCUSTOMPINCMD";
    char dll[]    = "";
    char dec[]    = "";
    char params[] = "LL";

    ASSERT_TRUE(g_pInstructionTable->AddCommand(name, dll, dec, params, 0, 2));

    char sameParams[]  = "LL";
    char otherParams[] = "LLL";
    char unknownName[] = "NOSUCHCMDXYZ";
    EXPECT_TRUE(g_pInstructionTable->FindInstructionWithNameAndParams(name, sameParams));
    EXPECT_FALSE(g_pInstructionTable->FindInstructionWithNameAndParams(name, otherParams));
    EXPECT_FALSE(g_pInstructionTable->FindInstructionWithNameAndParams(unknownName, sameParams));
}

// AddUniqueCommand adds the command once and is idempotent: a second call with
// the identical name+params reports success without changing findability.
TEST_F(InstructionTableTest, AddUniqueCommandIsIdempotent) {
    char name[]   = "MYUNIQUEPINCMD";
    char dll[]    = "";
    char dec[]    = "";
    char params[] = "L";

    ASSERT_TRUE(g_pInstructionTable->AddUniqueCommand(name, dll, dec, params, 0, 1));
    EXPECT_TRUE(g_pInstructionTable->FindInstructionWithNameAndParams(name, params));

    EXPECT_TRUE(g_pInstructionTable->AddUniqueCommand(name, dll, dec, params, 0, 1));
    EXPECT_TRUE(g_pInstructionTable->FindInstructionWithNameAndParams(name, params));
}

// TurnStringIntoCommand parses a well-formed "NAME%PARAMS%DECORATED" record and
// registers the command so it is findable by the parsed name and param types.
TEST_F(InstructionTableTest, TurnStringIntoCommandValidRegistersCommand) {
    char category[] = "test";
    char dllName[]  = "MYPLUGIN.DLL";
    char record[]   = "MYTURNCMD%LL%MYDECORATED";

    ASSERT_TRUE(g_pInstructionTable->TurnStringIntoCommand(category, dllName, record));

    char name[]   = "MYTURNCMD";
    char params[] = "LL";
    EXPECT_TRUE(g_pInstructionTable->FindInstructionWithNameAndParams(name, params));
}

// A record with no '%' separator is rejected.
TEST_F(InstructionTableTest, TurnStringIntoCommandNoSeparatorFails) {
    char category[] = "test";
    char dllName[]  = "MYPLUGIN.DLL";
    char record[]   = "NOPERCENT";

    EXPECT_FALSE(g_pInstructionTable->TurnStringIntoCommand(category, dllName, record));
}

// A record with only a single '%' separator (missing the decorated section) is rejected.
TEST_F(InstructionTableTest, TurnStringIntoCommandSingleSeparatorFails) {
    char category[] = "test";
    char dllName[]  = "MYPLUGIN.DLL";
    char record[]   = "NAMEONLY%PARAMONLY";

    EXPECT_FALSE(g_pInstructionTable->TurnStringIntoCommand(category, dllName, record));
}

// AddUserFunction registers a user function that becomes findable by name; an
// unregistered name resolves to null.
TEST_F(InstructionTableTest, AddUserFunctionBecomesFindableByName) {
    char name[]   = "MYUSERFUNCPIN";
    char params[] = "";

    ASSERT_TRUE(g_pInstructionTable->AddUserFunction(name, 0, params, 0, NULL));
    EXPECT_NE(g_pInstructionTable->FindUserFunction(name), nullptr);

    char unknownName[] = "NOSUCHUSERFUNCXYZ";
    EXPECT_EQ(g_pInstructionTable->FindUserFunction(unknownName), nullptr);
}

// ResolveEntry matches command names case-insensitively: a lowercase query
// must find a command registered in uppercase (exercises the strnicmp path).
TEST_F(InstructionTableTest, ResolveEntryMatchesCaseInsensitive) {
    char name[]   = "MYCASECMD";
    char dll[]    = "";
    char dec[]    = "";
    char params[] = "L";

    ASSERT_TRUE(g_pInstructionTable->AddCommand(name, dll, dec, params, 0, 1));

    // FindInstruction delegates to the same ResolveEntry path that uses strnicmp
    DWORD dwData = 0, dwParamMax = 0, dwLength = 0;
    CInstructionTableEntry* pRef = nullptr;
    char query[] = "mycasecmd";
    EXPECT_TRUE(g_pInstructionTable->FindInstruction(
        false, query, 0, &dwData, &dwParamMax, &dwLength, &pRef));
    EXPECT_NE(pRef, nullptr);
}

// --- v1 descriptor loading (replaces LoadStringA string-table parsing) -----

namespace {

DbpStatus DescStubInvoke(const DbpCallContext*, const DbpValue*, DbpValue*) {
    return kDbpOk;
}

const DbpCommandDesc kDescFixtureCommands[] = {
    {"DESCFILE CLOSE", "L", kDbpVoid, "File Number", &DescStubInvoke, 0, 0},
    {"DESCFILE EXIST", "S", kDbpInt32, "Filename", &DescStubInvoke, 0, 0},
    {"DESCFILE READ", "LL", kDbpInt32, "File Number, Variable", &DescStubInvoke,
     kDbpFlagByRefOut, 2},
};

const DbpPluginDescriptor kDescFixture = {
    DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "DescFile", 1,
    3, kDescFixtureCommands, nullptr, nullptr};

} // namespace

// A valid descriptor registers every command so it is findable by the
// keyword and param signature — no .rc string table, no mangled name.
TEST_F(InstructionTableTest, LoadCommandsFromDescriptorRegistersAllCommands) {
    char category[] = "file";
    char dllName[] = "DBProFile.dll";

    ASSERT_TRUE(g_pInstructionTable->LoadCommandsFromDescriptor(
        category, dllName, &kDescFixture));

    char name1[] = "DESCFILE CLOSE";
    char params1[] = "L";
    EXPECT_TRUE(g_pInstructionTable->FindInstructionWithNameAndParams(name1, params1));

    char name2[] = "DESCFILE EXIST";
    char params2[] = "S";
    EXPECT_TRUE(g_pInstructionTable->FindInstructionWithNameAndParams(name2, params2));
}

// A by-ref out command keeps the legacy +10 return-param encoding so the
// backend generates the store-to-variable code exactly as before.
TEST_F(InstructionTableTest, LoadCommandsFromDescriptorPreservesByRefEncoding) {
    char category[] = "file";
    char dllName[] = "DBProFile.dll";

    ASSERT_TRUE(g_pInstructionTable->LoadCommandsFromDescriptor(
        category, dllName, &kDescFixture));

    const CInstructionTableEntry* byRef =
        g_pInstructionTable->FindLastFriendOfName("DESCFILE READ");
    ASSERT_NE(byRef, nullptr);
    EXPECT_EQ(byRef->GetReturnParam(), 11u);
    EXPECT_EQ(byRef->GetReturnParamPlace(), 2u);

    const CInstructionTableEntry* plain =
        g_pInstructionTable->FindLastFriendOfName("DESCFILE EXIST");
    ASSERT_NE(plain, nullptr);
    EXPECT_EQ(plain->GetReturnParam(), 1u);
    EXPECT_EQ(plain->GetReturnParamPlace(), 0u);
}

TEST_F(InstructionTableTest, EarlierOverloadsAreNotReinsertedByLegacyLoad) {
    static const DbpCommandDesc kOvl[] = {
        {"MYOVL", "L", kDbpVoid, "", &DescStubInvoke, 0, 0},
        {"MYOVL", "LL", kDbpVoid, "", &DescStubInvoke, 0, 0},
        {"MYOVL", "LLL", kDbpVoid, "", &DescStubInvoke, 0, 0},
    };
    static const DbpPluginDescriptor kOvlDesc = {
        DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "OvlPlug", 1,
        3, kOvl, nullptr, nullptr};

    CInstructionTable table;
    ASSERT_TRUE(table.LoadCommandsFromDescriptor("test", "OvlPlug.dll", &kOvlDesc));
    // Legacy .rc entries for earlier overloads must be skipped, not re-inserted
    // with mangled names.
    ASSERT_TRUE(table.TurnStringIntoCommand("test", "OvlPlug.dll", "MYOVL%L%?Legacy1@@YAXH@Z"));
    ASSERT_TRUE(table.TurnStringIntoCommand("test", "OvlPlug.dll", "MYOVL%LL%?Legacy2@@YAXHH@Z"));

    CInstructionTableEntry* entry = table.FindReservedFunction("MYOVL");
    CInstructionTableEntry* last = table.FindLastFriendOfName("MYOVL");
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(last, nullptr);
    int count = 0;
    for (CInstructionTableEntry* it = entry; it != nullptr; it = it->GetNext()) {
        ++count;
        ASSERT_NE(it->GetDecoratedName(), nullptr);
        const std::string dec = it->GetDecoratedName()->GetStr();
        EXPECT_EQ(dec.rfind("DBP1:OvlPlug:MYOVL:", 0), 0u) << dec;
        if (it == last) break;
    }
    EXPECT_EQ(count, 3);
}

// Null descriptor, null DLL name, and empty plugin name are all rejected.
TEST_F(InstructionTableTest, LoadCommandsFromDescriptorRejectsBadInput) {
    char category[] = "file";
    char dllName[]  = "DBProFile.dll";

    EXPECT_FALSE(g_pInstructionTable->LoadCommandsFromDescriptor(category, dllName, nullptr));
    EXPECT_FALSE(g_pInstructionTable->LoadCommandsFromDescriptor(category, nullptr, &kDescFixture));

    DbpPluginDescriptor bad = kDescFixture;
    bad.magic = 0;
    EXPECT_FALSE(g_pInstructionTable->LoadCommandsFromDescriptor(category, dllName, &bad));
}

namespace {

// Absolute path of a plugin DLL next to the test binary: immune to
// whatever working directory earlier tests left behind.
std::string TestPluginsDirFile(const char* dllName) {
    char exePath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    std::string dir(exePath);
    const size_t slash = dir.find_last_of("\\/");
    if (slash != std::string::npos) dir.resize(slash);
    return dir + "\\plugins\\" + dllName;
}

std::vector<char> NulTerminated(const std::string& s) {
    std::vector<char> v(s.begin(), s.end());
    v.push_back('\0');
    return v;
}

const char* DecoratedOf(const CInstructionTableEntry* entry) {
    return (entry != nullptr && entry->GetDecoratedName() != nullptr)
        ? entry->GetDecoratedName()->GetStr() : nullptr;
}

} // namespace

// --- Slice 20/21: gated try-v1-first ---------------------------------------
//
// Each test below owns a FRESH CInstructionTable (cold, like production
// startup) instead of the shared global: first-wins duplicate tolerance
// makes any shared-table observation order-dependent, while a cold table
// mirrors exactly one production LoadCommandsFromDLL call. Default OFF
// keeps every golden byte-identical; gate ON overlays canonical tokens
// for the thunk-compatible subset while legacy still serves the rest.
TEST_F(InstructionTableTest, V1GateDefaultsOnAndServesMigratedDllWithLegacyFallback) {
    CInstructionTable table;
    EXPECT_TRUE(table.IsTryV1DescriptorsFirst());

    const std::string fileDll = TestPluginsDirFile("DBProFileDebug.dll");
    ASSERT_TRUE(std::filesystem::exists(fileDll)) << fileDll;
    char fileCategory[] = "file";
    std::vector<char> filePath = NulTerminated(fileDll);
    ASSERT_TRUE(table.LoadCommandsFromDLL(fileCategory, filePath.data()));
    EXPECT_STREQ(DecoratedOf(table.FindLastFriendOfName("CLOSE FILE")),
                 "DBP1:File:CLOSE FILE:L:V");
    EXPECT_STREQ(DecoratedOf(table.FindLastFriendOfName("READ BYTE")),
                 "?ReadByte@@YAHH@Z");

    const std::string setupDll = TestPluginsDirFile("DBProSetupDebug.dll");
    ASSERT_TRUE(std::filesystem::exists(setupDll)) << setupDll;
    char displayCategory[] = "display";
    std::vector<char> setupPath = NulTerminated(setupDll);
    ASSERT_TRUE(table.LoadCommandsFromDLL(displayCategory, setupPath.data()));
    EXPECT_STREQ(DecoratedOf(table.FindReservedFunction("SET DISPLAY MODE")),
                 "?SetDisplayModeEx@@YAXHHH@Z");
}

TEST_F(InstructionTableTest, ExplicitV1GateOffServesLegacyPathForMigratedDll) {
    CInstructionTable table;
    table.SetTryV1DescriptorsFirst(false);
    EXPECT_FALSE(table.IsTryV1DescriptorsFirst());

    const std::string dll = TestPluginsDirFile("DBProFileDebug.dll");
    ASSERT_TRUE(std::filesystem::exists(dll)) << dll;
    char category[] = "file";

    std::vector<char> path = NulTerminated(dll);
    ASSERT_TRUE(table.LoadCommandsFromDLL(category, path.data()));
    EXPECT_STREQ(DecoratedOf(table.FindLastFriendOfName("CLOSE FILE")),
                 "?CloseFile@@YAXH@Z");
    EXPECT_STREQ(DecoratedOf(table.FindLastFriendOfName("READ BYTE")),
                 "?ReadByte@@YAHH@Z");
}

TEST_F(InstructionTableTest, GatedLoadStoresCanonicalTokenForMigratedDll) {
    CInstructionTable table;
    table.SetTryV1DescriptorsFirst(true);
    const std::string dll = TestPluginsDirFile("DBProSystemDebug.dll");
    ASSERT_TRUE(std::filesystem::exists(dll)) << dll;
    char category[] = "system";

    // Production flow in one call: probe registers the token first, the
    // legacy pass then runs and must NOT clobber it (identical-skip).
    std::vector<char> path = NulTerminated(dll);
    ASSERT_TRUE(table.LoadCommandsFromDLL(category, path.data()));
    EXPECT_STREQ(DecoratedOf(table.FindLastFriendOfName("DISABLE ESCAPEKEY")),
                 "DBP1:System:DISABLE ESCAPEKEY::V");
}

TEST_F(InstructionTableTest, ProbeHitsMigratedDllAndMissesOtherwise) {
    CInstructionTable table;
    char category[] = "file";
    const std::string dll = TestPluginsDirFile("DBProFileDebug.dll");
    ASSERT_TRUE(std::filesystem::exists(dll)) << dll;
    std::vector<char> path = NulTerminated(dll);
    EXPECT_TRUE(table.TryLoadCommandsFromDescriptor(category, path.data()));

    char missing[] = "Z:\\no-such-dir\\no-such-plugin.dll";
    EXPECT_FALSE(table.TryLoadCommandsFromDescriptor(category, missing));
}

// Slice 21 (RED): the probe is selective — a thunk-incompatible command
// (READ BYTE is by-ref: kDbpFlagByRefOut) must NEVER gain a canonical
// token. Tokenizing unthunkable commands would turn working programs
// into boot errors, so the legacy spelling stays the only registration
// for such commands while compatible siblings take tokens.
TEST_F(InstructionTableTest, ProbeLeavesIncompatibleCommandsOnLegacySpelling) {
    CInstructionTable table;
    table.SetTryV1DescriptorsFirst(true);
    char category[] = "file";
    const std::string dll = TestPluginsDirFile("DBProFileDebug.dll");
    ASSERT_TRUE(std::filesystem::exists(dll)) << dll;
    std::vector<char> path = NulTerminated(dll);
    // One production-order call: probe registers tokens first, the legacy
    // pass then fills the rest without clobbering (identical-skip).
    ASSERT_TRUE(table.LoadCommandsFromDLL(category, path.data()));

    EXPECT_STREQ(DecoratedOf(table.FindLastFriendOfName("READ BYTE")),
                 "?ReadByte@@YAHH@Z");
    EXPECT_STREQ(DecoratedOf(table.FindLastFriendOfName("CLOSE FILE")),
                 "DBP1:File:CLOSE FILE:L:V");
}
