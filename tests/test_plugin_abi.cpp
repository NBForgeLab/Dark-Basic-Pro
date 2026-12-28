#include <gtest/gtest.h>

#include <windows.h>

#include "DbpPluginAbi.h"
#include "PluginManager.h"
#include "EXEBlock.h"
#include "globstruct.h"

// Task 1 (RED): stable C ABI surface. These must fail to compile until
// DbpPluginAbi.h exists — that missing-header failure IS the red signal.

TEST(PluginAbiTest, AbiVersionIsOne) {
    EXPECT_EQ(DBP_PLUGIN_ABI_VERSION, 1u);
}

TEST(PluginAbiTest, AbiMagicMatchesDbppTag) {
    EXPECT_EQ(DBP_PLUGIN_ABI_MAGIC, 0x44504250u);
}

TEST(PluginAbiTest, StringHandleIs64Bit) {
    // String handles must never truncate on x64: this is the K-vs-_K
    // bug class made impossible by construction.
    EXPECT_EQ(sizeof(DbpStringHandle), 8u);
}

TEST(PluginAbiTest, ExportNamesAreUndecorated) {
    EXPECT_STREQ(DBP_PLUGIN_EXPORT_DESCRIPTOR, "Dbp_GetPluginDescriptor");
    EXPECT_STREQ(DBP_PLUGIN_EXPORT_INITIALIZE, "Dbp_InitializePlugin");
    EXPECT_STREQ(DBP_PLUGIN_EXPORT_SHUTDOWN, "Dbp_ShutdownPlugin");
}

TEST(PluginAbiTest, NullDescriptorFailsValidation) {
    EXPECT_NE(Dbp_ValidateDescriptor(nullptr), nullptr);
}

// --- Task 2 (RED): PluginManager registry + validation ---------------------

namespace {

DbpStatus TestInvoke(const DbpCallContext*, const DbpValue*, DbpValue*) {
    return kDbpOk;
}

const DbpCommandDesc kTestCommands[] = {
    {"CLOSE FILE", "L", kDbpVoid, "File Number", &TestInvoke, 0},
    {"FILE EXIST", "LS", kDbpInt32, "Filename", &TestInvoke, 0},
};

const DbpPluginDescriptor kGoodDescriptor = {
    DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "DBProFile", 1,
    2, kTestCommands, nullptr, nullptr};

} // namespace

TEST(PluginManagerTest, RejectsBadMagic) {
    dbp::plugin::PluginManager mgr;
    DbpPluginDescriptor bad = kGoodDescriptor;
    bad.magic = 0;
    auto result = mgr.RegisterDescriptor("DBProFile.dll", &bad);
    EXPECT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code,
              dbp::plugin::PluginLoadErrorCode::InvalidDescriptor);
}

TEST(PluginManagerTest, RejectsWrongAbiVersion) {
    dbp::plugin::PluginManager mgr;
    DbpPluginDescriptor bad = kGoodDescriptor;
    bad.abiVersion = 999;
    auto result = mgr.RegisterDescriptor("DBProFile.dll", &bad);
    EXPECT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code,
              dbp::plugin::PluginLoadErrorCode::AbiVersionMismatch);
}

TEST(PluginManagerTest, ResolvesKeywordToInvoke) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProFile.dll", &kGoodDescriptor).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCommand("FILE EXIST");
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(cmd->invoke, &TestInvoke);
    EXPECT_EQ(mgr.PluginCount(), 1u);
}

TEST(PluginManagerTest, KeywordLookupIsCaseInsensitive) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProFile.dll", &kGoodDescriptor).has_value());
    EXPECT_NE(mgr.ResolveCommand("file exist"), nullptr);
    EXPECT_NE(mgr.ResolveCommand("Close File"), nullptr);
}

TEST(PluginManagerTest, UnknownKeywordResolvesToNull) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProFile.dll", &kGoodDescriptor).has_value());
    EXPECT_EQ(mgr.ResolveCommand("NO SUCH COMMAND"), nullptr);
}

TEST(PluginManagerTest, RejectsDuplicateKeywordAcrossPlugins) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("a.dll", &kGoodDescriptor).has_value());
    DbpPluginDescriptor other = kGoodDescriptor;
    other.pluginName = "OtherPlugin";
    auto result = mgr.RegisterDescriptor("b.dll", &other);
    EXPECT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code,
              dbp::plugin::PluginLoadErrorCode::DuplicateKeyword);
}

TEST(PluginManagerTest, SamePluginNameMayReloadItsKeywords) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("a.dll", &kGoodDescriptor).has_value());
    // Same plugin (e.g. reloaded copy): keywords merge as overloads.
    EXPECT_TRUE(mgr.RegisterDescriptor("b.dll", &kGoodDescriptor).has_value());
    EXPECT_EQ(mgr.PluginCount(), 2u);
}

// --- Slice 13 (RED): overloads ------------------------------------------------
//
// Legacy tables legitimately repeat a keyword with different signatures
// (LOAD SOUND x4, STR$ x5, CALL DLL x22). The manager must keep every
// overload and resolve exact (keyword, signature) pairs; the future
// compiler needs this to pick overloads at compile time.
namespace {

DbpStatus OverloadInvoke(const DbpCallContext*, const DbpValue*, DbpValue*) {
    return kDbpOk;
}

const DbpCommandDesc kOverloadCommands[] = {
    {"LOAD SOUND", "SL", kDbpVoid, "Filename, Sound Number", &OverloadInvoke, 0},
    {"LOAD SOUND", "SLL", kDbpVoid, "Filename, Sound Number, Flag", &OverloadInvoke, 0},
};

const DbpPluginDescriptor kOverloadDescriptor = {
    DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "Sound", 1,
    2, kOverloadCommands, nullptr, nullptr};

} // namespace

TEST(PluginManagerTest, KeepsOverloadsWithinOnePlugin) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(
        mgr.RegisterDescriptor("DBProSoundDebug.dll", &kOverloadDescriptor).has_value());
    EXPECT_EQ(mgr.PluginCount(), 1u);

    const DbpCommandDesc* two = mgr.ResolveCommandExact("LOAD SOUND", "SL");
    const DbpCommandDesc* three = mgr.ResolveCommandExact("LOAD SOUND", "SLL");
    ASSERT_NE(two, nullptr);
    ASSERT_NE(three, nullptr);
    EXPECT_NE(two, three);
    EXPECT_EQ(three->paramSig, std::string("SLL"));
    EXPECT_EQ(mgr.ResolveCommandExact("LOAD SOUND", "SLLL"), nullptr);
    EXPECT_EQ(mgr.ResolveCommandExact("load sound", "sl"), two);
}

namespace {

const DbpCommandDesc kCrossPluginCommandsA[] = {
    {"MAKE STATIC OBJECT", "L", kDbpVoid, "Object Number", &OverloadInvoke, 0},
    {"DELETE STATIC OBJECTS", "", kDbpVoid, "", &OverloadInvoke, 0},
};

const DbpPluginDescriptor kCrossPluginDescriptorA = {
    DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "Basic3D", 1,
    2, kCrossPluginCommandsA, nullptr, nullptr};

const DbpCommandDesc kCrossPluginCommandsB[] = {
    {"MAKE STATIC OBJECT", "LLLLL", kDbpVoid, "Object Number, Collision, Value, Shadow, Portal", &OverloadInvoke, 0},
    {"DELETE STATIC OBJECTS", "", kDbpVoid, "", &OverloadInvoke, 0},
};

const DbpPluginDescriptor kCrossPluginDescriptorB = {
    DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "GameFX", 1,
    2, kCrossPluginCommandsB, nullptr, nullptr};

} // namespace

TEST(PluginManagerTest, AllowsOverloadsAcrossDifferentPlugins) {
    dbp::plugin::PluginManager mgr;
    // Register Basic3D which has MAKE STATIC OBJECT with paramSig "L"
    ASSERT_TRUE(
        mgr.RegisterDescriptor("DBProBasic3DDebug.dll", &kCrossPluginDescriptorA).has_value());

    // Only testing the overload command here: distinct signature "LLLLL"
    const DbpCommandDesc kOnlyOverloadCommand[] = {
        {"MAKE STATIC OBJECT", "LLLLL", kDbpVoid, "Object Number, Collision, Value, Shadow, Portal", &OverloadInvoke, 0},
    };
    const DbpPluginDescriptor kOnlyOverloadDesc = {
        DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "GameFX", 1,
        1, kOnlyOverloadCommand, nullptr, nullptr};

    // Should succeed even with default Reject policy because signatures differ (overload, not duplicate)
    ASSERT_TRUE(
        mgr.RegisterDescriptor("DBProGameFX.dll", &kOnlyOverloadDesc, dbp::plugin::DuplicateKeywordPolicy::Reject).has_value());
    EXPECT_EQ(mgr.PluginCount(), 2u);

    const DbpCommandDesc* oneParam = mgr.ResolveCommandExact("MAKE STATIC OBJECT", "L");
    const DbpCommandDesc* fiveParam = mgr.ResolveCommandExact("MAKE STATIC OBJECT", "LLLLL");
    ASSERT_NE(oneParam, nullptr);
    ASSERT_NE(fiveParam, nullptr);
    EXPECT_NE(oneParam, fiveParam);
    EXPECT_EQ(oneParam->paramSig, std::string("L"));
    EXPECT_EQ(fiveParam->paramSig, std::string("LLLLL"));
}

TEST(PluginManagerTest, DuplicateKeywordPolicyIgnorePermitsExactDuplicateAcrossPlugins) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(
        mgr.RegisterDescriptor("DBProBasic3DDebug.dll", &kCrossPluginDescriptorA).has_value());

    // Under default Reject policy, registering kCrossPluginDescriptorB fails due to DELETE STATIC OBJECTS (same paramSig "")
    {
        dbp::plugin::PluginManager strictMgr;
        ASSERT_TRUE(strictMgr.RegisterDescriptor("DBProBasic3DDebug.dll", &kCrossPluginDescriptorA).has_value());
        auto rejectResult = strictMgr.RegisterDescriptor(
            "DBProGameFX.dll", &kCrossPluginDescriptorB, dbp::plugin::DuplicateKeywordPolicy::Reject);
        EXPECT_FALSE(rejectResult.has_value());
        EXPECT_EQ(rejectResult.error().code, dbp::plugin::PluginLoadErrorCode::DuplicateKeyword);
    }

    // Under Ignore policy (runtime behavior), registration succeeds and registers the plugin
    auto ignoreResult = mgr.RegisterDescriptor(
        "DBProGameFX.dll", &kCrossPluginDescriptorB, dbp::plugin::DuplicateKeywordPolicy::Ignore);
    ASSERT_TRUE(ignoreResult.has_value());
    EXPECT_EQ(mgr.PluginCount(), 2u);

    // Call tokens resolve to their respective plugin commands
    const DbpCommandDesc* cmdA = mgr.ResolveCallToken("DBP1:Basic3D:DELETE STATIC OBJECTS::V");
    const DbpCommandDesc* cmdB = mgr.ResolveCallToken("DBP1:GameFX:DELETE STATIC OBJECTS::V");
    ASSERT_NE(cmdA, nullptr);
    ASSERT_NE(cmdB, nullptr);

    // Unqualified keyword lookup returns the first registered plugin's command
    const DbpCommandDesc* unqualified = mgr.ResolveCommand("DELETE STATIC OBJECTS");
    ASSERT_NE(unqualified, nullptr);
    EXPECT_EQ(unqualified, cmdA);

    // Overloaded command is also accessible
    const DbpCommandDesc* overload = mgr.ResolveCommandExact("MAKE STATIC OBJECT", "LLLLL");
    ASSERT_NE(overload, nullptr);
    EXPECT_EQ(overload->paramSig, std::string("LLLLL"));
}

// --- Task 3: host-services handshake validation ----------------------------

namespace {

DbpHostServices WellFormedHost() {
    DbpHostServices host{};
    host.structSize = sizeof(DbpHostServices);
    host.abiVersion = DBP_PLUGIN_ABI_VERSION;
    return host;
}

} // namespace

TEST(PluginHandshakeTest, RejectsNullHostServices) {
    EXPECT_NE(Dbp_ValidateHostServices(nullptr), nullptr);
}

TEST(PluginHandshakeTest, RejectsUndersizedHostServices) {
    DbpHostServices host = WellFormedHost();
    host.structSize = 4;
    EXPECT_NE(Dbp_ValidateHostServices(&host), nullptr);
}

TEST(PluginHandshakeTest, RejectsWrongAbiVersion) {
    DbpHostServices host = WellFormedHost();
    host.abiVersion = 999;
    EXPECT_NE(Dbp_ValidateHostServices(&host), nullptr);
}

TEST(PluginHandshakeTest, AcceptsWellFormedHostServices) {
    const DbpHostServices host = WellFormedHost();
    EXPECT_EQ(Dbp_ValidateHostServices(&host), nullptr);
}

TEST(PluginHandshakeTest, NegotiateRejectsMismatchWithDllContext) {
    const dbp::plugin::PluginManager mgr;
    DbpHostServices host = WellFormedHost();
    host.abiVersion = 999;
    auto result = mgr.NegotiateHostServices("DBProFile.dll", &host);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code,
              dbp::plugin::PluginLoadErrorCode::AbiVersionMismatch);
    EXPECT_EQ(result.error().dllName, "DBProFile.dll");
}

TEST(PluginHandshakeTest, NegotiateAcceptsWellFormedOffer) {
    const dbp::plugin::PluginManager mgr;
    const DbpHostServices host = WellFormedHost();
    EXPECT_TRUE(mgr.NegotiateHostServices("DBProFile.dll", &host).has_value());
}

// --- Slice 4 (RED): by-ref out flag ----------------------------------------

TEST(PluginAbiTest, DescriptorWithByRefFlagValidates) {
    static const DbpCommandDesc cmds[] = {
        {"READ BYTE", "LL", kDbpInt32, "File Number, Variable", &TestInvoke,
         kDbpFlagByRefOut, 2},
    };
    const DbpPluginDescriptor desc = {DBP_PLUGIN_ABI_MAGIC,
                                      DBP_PLUGIN_ABI_VERSION, "P", 1, 1, cmds,
                                      nullptr, nullptr};
    EXPECT_EQ(Dbp_ValidateDescriptor(&desc), nullptr);
}

TEST(PluginAbiTest, DescriptorRejectsInvalidStarIndex) {
    static const DbpCommandDesc missingStar[] = {
        {"READ BYTE", "LL", kDbpInt32, "File Number, Variable", &TestInvoke,
         kDbpFlagByRefOut, 0},
    };
    const DbpPluginDescriptor badMissing = {DBP_PLUGIN_ABI_MAGIC,
                                            DBP_PLUGIN_ABI_VERSION, "P", 1, 1,
                                            missingStar, nullptr, nullptr};
    EXPECT_NE(Dbp_ValidateDescriptor(&badMissing), nullptr);

    static const DbpCommandDesc outOfRange[] = {
        {"READ BYTE", "LL", kDbpInt32, "File Number, Variable", &TestInvoke,
         kDbpFlagByRefOut, 3},
    };
    const DbpPluginDescriptor badRange = {DBP_PLUGIN_ABI_MAGIC,
                                          DBP_PLUGIN_ABI_VERSION, "P", 1, 1,
                                          outOfRange, nullptr, nullptr};
    EXPECT_NE(Dbp_ValidateDescriptor(&badRange), nullptr);

    static const DbpCommandDesc unexpectedStar[] = {
        {"FILE EXIST", "S", kDbpInt32, "Filename", &TestInvoke, 0, 1},
    };
    const DbpPluginDescriptor badUnexpected = {DBP_PLUGIN_ABI_MAGIC,
                                               DBP_PLUGIN_ABI_VERSION, "P", 1, 1,
                                               unexpectedStar, nullptr, nullptr};
    EXPECT_NE(Dbp_ValidateDescriptor(&badUnexpected), nullptr);
}

TEST(PluginAbiTest, DescriptorWithUnknownFlagsRejected) {
    static const DbpCommandDesc cmds[] = {
        {"READ BYTE", "LL", kDbpInt32, "File Number, Variable", &TestInvoke,
         0x80000000u, 0},
    };
    const DbpPluginDescriptor desc = {DBP_PLUGIN_ABI_MAGIC,
                                      DBP_PLUGIN_ABI_VERSION, "P", 1, 1, cmds,
                                      nullptr, nullptr};
    EXPECT_NE(Dbp_ValidateDescriptor(&desc), nullptr);
}

// --- Slice 2+3 (RED): legacy return-param mapping + canonical call tokens --

TEST(PluginAbiCompatTest, MapsDbpTypesToLegacyReturnParams) {
    using dbp::plugin::DbpTypeToLegacyReturnParam;
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpVoid), 0u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpInt32), 1u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpFloat32), 2u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpString), 3u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpBool32), 4u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpInt8), 5u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpInt16), 6u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpUInt32), 7u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpFloat64), 8u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpInt64), 9u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpArrayHandle), 7u);
    EXPECT_EQ(DbpTypeToLegacyReturnParam(kDbpAny), 501u);
}

TEST(PluginAbiCompatTest, FormatsCanonicalCallToken) {
    EXPECT_EQ(dbp::plugin::FormatCallToken("File", "CLOSE FILE", "L", kDbpVoid),
              "DBP1:File:CLOSE FILE:L:V");
    EXPECT_EQ(dbp::plugin::FormatCallToken("File", "APPNAME$", "0", kDbpString),
              "DBP1:File:APPNAME$::S");
    EXPECT_EQ(dbp::plugin::FormatCallToken("System", "CALL DLL", "ls", kDbpInt32),
              "DBP1:System:CALL DLL:LS:L");
}

TEST(PluginAbiCompatTest, ParsesCanonicalCallToken) {
    std::string plugin;
    std::string keyword;
    std::string paramSig;
    DbpType retType = kDbpVoid;
    ASSERT_TRUE(dbp::plugin::ParseCallToken(
        "DBP1:File:CLOSE FILE:L:V", plugin, keyword, paramSig, retType));
    EXPECT_EQ(plugin, "File");
    EXPECT_EQ(keyword, "CLOSE FILE");
    EXPECT_EQ(paramSig, "L");
    EXPECT_EQ(retType, kDbpVoid);

    ASSERT_TRUE(dbp::plugin::ParseCallToken(
        "DBP1:File:APPNAME$::S", plugin, keyword, paramSig, retType));
    EXPECT_EQ(plugin, "File");
    EXPECT_EQ(keyword, "APPNAME$");
    EXPECT_EQ(paramSig, "");
    EXPECT_EQ(retType, kDbpString);

    EXPECT_FALSE(dbp::plugin::ParseCallToken(
        "?CloseFile@@YAXH@Z", plugin, keyword, paramSig, retType));
    EXPECT_FALSE(dbp::plugin::ParseCallToken(
        "DBP1:File", plugin, keyword, paramSig, retType));
    // Legacy ambiguous 3-part tokens must fail closed.
    EXPECT_FALSE(dbp::plugin::ParseCallToken(
        "DBP1:File:CLOSE FILE", plugin, keyword, paramSig, retType));
    EXPECT_FALSE(dbp::plugin::ParseCallToken(
        "DBP1:File:CLOSE FILE:L:?", plugin, keyword, paramSig, retType));
    EXPECT_FALSE(dbp::plugin::ParseCallToken(
        "", plugin, keyword, paramSig, retType));
}

TEST(PluginManagerTest, ResolvesCanonicalCallTokenToExactOverload) {
    dbp::plugin::PluginManager mgr;
    DbpPluginDescriptor desc = kGoodDescriptor;
    desc.pluginName = "DBProFile";
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProFile.dll", &desc).has_value());
    const DbpCommandDesc* cmd =
        mgr.ResolveCallToken("DBP1:DBProFile:FILE EXIST:LS:L");
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(cmd->invoke, &TestInvoke);
    EXPECT_EQ(mgr.ResolveCallToken("DBP1:DBProFile:FILE EXIST:S:L"), nullptr);
    EXPECT_EQ(mgr.ResolveCallToken("DBP1:DBProFile:FILE EXIST"), nullptr);
    EXPECT_EQ(mgr.ResolveCallToken("DBP1:DBProFile:NO SUCH CMD::V"), nullptr);
    EXPECT_EQ(mgr.ResolveCallToken("?FileExist@@YAH_K@Z"), nullptr);

    static const DbpCommandDesc kCallDllOverloads[] = {
        {"CALL DLL", "LS", kDbpVoid, "", &TestInvoke, 0, 0},
        {"CALL DLL", "LS", kDbpInt32, "", &OverloadInvoke, 0, 0},
        {"CALL DLL", "LSX", kDbpInt32, "", &OverloadInvoke, 0, 0},
    };
    const DbpPluginDescriptor callDllDesc = {
        DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "System", 1,
        3, kCallDllOverloads, nullptr, nullptr};
    dbp::plugin::PluginManager sysMgr;
    ASSERT_TRUE(sysMgr.RegisterDescriptor("DBProSystemDebug.dll", &callDllDesc).has_value());
    EXPECT_EQ(sysMgr.ResolveCallToken("DBP1:System:CALL DLL:LS:V"), &kCallDllOverloads[0]);
    EXPECT_EQ(sysMgr.ResolveCallToken("DBP1:System:CALL DLL:LS:L"), &kCallDllOverloads[1]);
    EXPECT_EQ(sysMgr.ResolveCallToken("DBP1:System:CALL DLL:LSX:L"), &kCallDllOverloads[2]);
}

TEST(PluginManagerTest, LifecycleRunsInSpecOrderAndReversesOnShutdown) {
    static std::vector<std::string> log;
    log.clear();

    struct Hooks {
        static DbpStatus InitA(const DbpHostServices*) { log.push_back("initA"); return kDbpOk; }
        static DbpStatus InitB(const DbpHostServices*) { log.push_back("initB"); return kDbpOk; }
        static DbpStatus LoadA(const DbpHostServices*) { log.push_back("loadA"); return kDbpOk; }
        static DbpStatus LoadB(const DbpHostServices*) { log.push_back("loadB"); return kDbpOk; }
        static DbpStatus UnloadA(const DbpHostServices*) { log.push_back("unloadA"); return kDbpOk; }
        static DbpStatus UnloadB(const DbpHostServices*) { log.push_back("unloadB"); return kDbpOk; }
        static void ShutA() { log.push_back("shutA"); }
        static void ShutB() { log.push_back("shutB"); }
    };

    static const DbpCommandDesc cmdsA[] = {{"LC_CMD_A", "", kDbpVoid, "", &TestInvoke, 0, 0}};
    static const DbpCommandDesc cmdsB[] = {{"LC_CMD_B", "", kDbpVoid, "", &TestInvoke, 0, 0}};
    static const DbpPluginDescriptor descA = {
        DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "A", 1, 1, cmdsA,
        &Hooks::LoadA, &Hooks::UnloadA};
    static const DbpPluginDescriptor descB = {
        DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "B", 1, 1, cmdsB,
        &Hooks::LoadB, &Hooks::UnloadB};

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor(
        "A.dll", &descA, dbp::plugin::DuplicateKeywordPolicy::Reject,
        {&Hooks::InitA, &Hooks::ShutA}).has_value());
    ASSERT_TRUE(mgr.RegisterDescriptor(
        "B.dll", &descB, dbp::plugin::DuplicateKeywordPolicy::Reject,
        {&Hooks::InitB, &Hooks::ShutB}).has_value());

    const DbpHostServices host = WellFormedHost();
    ASSERT_TRUE(mgr.InitializeAll(&host).has_value());
    ASSERT_TRUE(mgr.LoadAll(&host).has_value());
    mgr.ShutdownAll(&host);

    const std::vector<std::string> expected = {
        "initA", "initB", "loadA", "loadB",
        "unloadB", "unloadA", "shutB", "shutA"};
    EXPECT_EQ(log, expected);
}

// --- Slice 5 (RED): live v1 descriptor inside the real File plugin DLL ----
//
// Loads the built DBProFileDebug.dll (same relative lookup as the legacy
// plugin tests) and demands the three undecorated v1 exports. Before the
// File migration this fails at GetProcAddress — the missing feature —
// after it, the on-disk descriptor validates and resolves end to end.
namespace {

HMODULE LoadFilePluginForAbiTest() {
    HMODULE mod = LoadLibraryA("plugins/DBProFileDebug.dll");
    if (mod == nullptr) {
        mod = LoadLibraryA("DBProFileDebug.dll");
    }
    return mod;
}

HMODULE LoadNamedPluginForAbiTest(const char* dirName, const char* bareName) {
    HMODULE mod = LoadLibraryA(dirName);
    if (mod == nullptr) {
        mod = LoadLibraryA(bareName);
    }
    return mod;
}

const DbpPluginDescriptor* LoadV1DescriptorForAbiTest(
    HMODULE mod, const char* dllLabel) {
    using GetDescriptorFn = const DbpPluginDescriptor* (*)();
    auto getDescriptor = reinterpret_cast<GetDescriptorFn>(
        GetProcAddress(mod, DBP_PLUGIN_EXPORT_DESCRIPTOR));
    EXPECT_NE(getDescriptor, nullptr)
        << dllLabel << " has no v1 descriptor export (not migrated yet)";
    if (getDescriptor == nullptr) {
        return nullptr;
    }
    return getDescriptor();
}

} // namespace

TEST(PluginDescriptorLiveTest, FilePluginExposesV1Descriptor) {
    HMODULE mod = LoadFilePluginForAbiTest();
    ASSERT_NE(mod, nullptr) << "Failed to load DBProFileDebug.dll";

    using GetDescriptorFn = const DbpPluginDescriptor* (*)();
    auto getDescriptor = reinterpret_cast<GetDescriptorFn>(
        GetProcAddress(mod, DBP_PLUGIN_EXPORT_DESCRIPTOR));
    ASSERT_NE(getDescriptor, nullptr)
        << "DBProFileDebug.dll has no v1 descriptor export (not migrated yet)";

    const DbpPluginDescriptor* desc = getDescriptor();
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "File");
    EXPECT_EQ(desc->commandCount, 61u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProFileDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:File:COPY FILE:SS:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    using InitFn = DbpStatus (*)(const DbpHostServices*);
    auto init = reinterpret_cast<InitFn>(
        GetProcAddress(mod, DBP_PLUGIN_EXPORT_INITIALIZE));
    EXPECT_NE(init, nullptr);
    EXPECT_NE(GetProcAddress(mod, DBP_PLUGIN_EXPORT_SHUTDOWN), nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, SystemPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProSystemDebug.dll",
                                            "DBProSystemDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProSystemDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProSystemDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "System");
    EXPECT_EQ(desc->commandCount, 47u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProSystemDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:System:SYSTEM DMEM AVAILABLE::L");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, TextPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProTextDebug.dll",
                                            "DBProTextDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProTextDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProTextDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Text");
    EXPECT_EQ(desc->commandCount, 44u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProTextDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Text:SET TEXT SIZE:L:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, MemblocksPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProMemblocksDebug.dll",
                                            "DBProMemblocksDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProMemblocksDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProMemblocksDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Memblocks");
    EXPECT_EQ(desc->commandCount, 25u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProMemblocksDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Memblocks:MAKE MEMBLOCK:LL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, InputPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProInputDebug.dll",
                                            "DBProInputDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProInputDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProInputDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Input");
    EXPECT_EQ(desc->commandCount, 80u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProInputDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Input:KEYSTATE:L:L");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, SoundPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProSoundDebug.dll",
                                            "DBProSoundDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProSoundDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProSoundDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Sound");
    EXPECT_EQ(desc->commandCount, 47u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProSoundDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Sound:LOAD SOUND:SL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, MusicPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProMusicDebug.dll",
                                            "DBProMusicDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProMusicDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProMusicDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Music");
    EXPECT_EQ(desc->commandCount, 17u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProMusicDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Music:PLAY MUSIC:L:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, ImagePluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProImageDebug.dll",
                                            "DBProImageDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProImageDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProImageDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Image");
    EXPECT_EQ(desc->commandCount, 26u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProImageDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Image:LOAD IMAGE:SL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, SpritesPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProSpritesDebug.dll",
                                            "DBProSpritesDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProSpritesDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProSpritesDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Sprites");
    EXPECT_EQ(desc->commandCount, 50u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProSpritesDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Sprites:SPRITE EXIST:L:L");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, FtpPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProFTPDebug.dll",
                                            "DBProFTPDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProFTPDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProFTPDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "FTP");
    EXPECT_EQ(desc->commandCount, 27u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProFTPDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:FTP:FTP CONNECT:SSS:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, BitmapPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProBitmapDebug.dll",
                                            "DBProBitmapDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProBitmapDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProBitmapDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Bitmap");
    EXPECT_EQ(desc->commandCount, 29u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProBitmapDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Bitmap:CREATE BITMAP:LLL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, AnimationPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProAnimationDebug.dll",
                                            "DBProAnimationDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProAnimationDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProAnimationDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Animation");
    EXPECT_EQ(desc->commandCount, 28u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProAnimationDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Animation:PLAY ANIMATION:L:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, CameraPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProCameraDebug.dll",
                                            "DBProCameraDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProCameraDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProCameraDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Camera");
    EXPECT_EQ(desc->commandCount, 84u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProCameraDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Camera:POSITION CAMERA:FFF:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, MatrixPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProMatrixDebug.dll",
                                            "DBProMatrixDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProMatrixDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProMatrixDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Matrix");
    EXPECT_EQ(desc->commandCount, 34u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProMatrixDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Matrix:MAKE MATRIX:LFFLL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, LightPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProLightDebug.dll",
                                            "DBProLightDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProLightDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProLightDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Light");
    EXPECT_EQ(desc->commandCount, 41u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProLightDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Light:MAKE LIGHT:L:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, MultiplayerIpReleasesPreviousDestination) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProMultiplayerPlusDebug.dll",
                                            "DBProMultiplayerPlusDebug.dll");
    ASSERT_NE(mod, nullptr);
    const auto* desc = LoadV1DescriptorForAbiTest(mod, "DBProMultiplayerPlusDebug.dll");
    ASSERT_NE(desc, nullptr);
    auto receive = reinterpret_cast<void (*)(void*)>(
        GetProcAddress(mod, "?ReceiveCoreDataPtr@@YAXPEAX@Z"));
    ASSERT_NE(receive, nullptr);
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProMultiplayerPlusDebug.dll", desc).has_value());
    const auto* cmd = mgr.ResolveCallToken("DBP1:MultiplayerPlus:MULTIPLAYER GET IP ADDRESS::S");
    ASSERT_NE(cmd, nullptr);

    static char previous[] = "previous";
    static char replacement[1024];
    static int releases;
    releases = 0;
    GlobStruct core{};
    core.CreateDeleteString = [](DWORD_PTR* slot, DWORD size) {
        if (size == 0) {
            EXPECT_EQ(*slot, reinterpret_cast<DWORD_PTR>(previous));
            ++releases;
            *slot = 0;
        } else {
            ASSERT_LE(size, sizeof(replacement));
            *slot = reinterpret_cast<DWORD_PTR>(replacement);
        }
    };
    DbpCallContext ctx{};
    ctx.oldDestStr = reinterpret_cast<DWORD_PTR>(previous);
    DbpValue result{};
    receive(&core);
    EXPECT_EQ(cmd->invoke(&ctx, nullptr, &result), kDbpOk);
    receive(nullptr);
    EXPECT_EQ(releases, 1);
    EXPECT_EQ(result.type, kDbpString);
    EXPECT_EQ(result.as.str, reinterpret_cast<DWORD_PTR>(replacement));
    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, MultiplayerPlusPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProMultiplayerPlusDebug.dll",
                                            "DBProMultiplayerPlusDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProMultiplayerPlusDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProMultiplayerPlusDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "MultiplayerPlus");
    EXPECT_EQ(desc->commandCount, 34u); // 35 rows minus dangling MULTIPLAYER START

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProMultiplayerPlusDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd =
        mgr.ResolveCallToken("DBP1:MultiplayerPlus:MULTIPLAYER CREATE TCP SERVER:S:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, EnhancementsPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/EnhancementsFREE.dll",
                                            "EnhancementsFREE.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load EnhancementsFREE.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "EnhancementsFREE.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Enhancements");
    EXPECT_EQ(desc->commandCount, 43u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("EnhancementsFREE.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Enhancements:ADD FILE TO BLOCK:LS:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, OdePluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProODEDebug.dll",
                                            "DBProODEDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProODEDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProODEDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "ODE");
    EXPECT_EQ(desc->commandCount, 124u); // Real Shared/ODE/ODE.rc (all 124 ODE commands)

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProODEDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:ODE:ODE START::V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, DarkLightsPluginExposesV1Descriptor) {
    // LightMapper links the Basic3D plugin (mesh access for lightmap
    // objects); pre-load that sibling first, exactly as the production
    // plugin directory carries all siblings together.
    HMODULE basic3d = LoadNamedPluginForAbiTest("plugins/DBProBasic3DDebug.dll",
                                                "DBProBasic3DDebug.dll");
    ASSERT_NE(basic3d, nullptr) << "Failed to load DBProBasic3DDebug.dll";
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/LightMapper.dll",
                                            "LightMapper.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load LightMapper.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "LightMapper.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "DarkLIGHTS");
    EXPECT_EQ(desc->commandCount, 41u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("LightMapper.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:DarkLIGHTS:LM START::V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
    FreeLibrary(basic3d);
}

TEST(PluginDescriptorLiveTest, Basic2DPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProBasic2DDebug.dll",
                                            "DBProBasic2DDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProBasic2DDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProBasic2DDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Basic2D");
    EXPECT_EQ(desc->commandCount, 18u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProBasic2DDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Basic2D:INK:LL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, VectorsPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProVectorsDebug.dll",
                                            "DBProVectorsDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProVectorsDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProVectorsDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Vectors");
    EXPECT_EQ(desc->commandCount, 110u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProVectorsDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Vectors:MAKE VECTOR2:L:L");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, ParticlesPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProParticlesDebug.dll",
                                            "DBProParticlesDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProParticlesDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProParticlesDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Particles");
    EXPECT_EQ(desc->commandCount, 28u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProParticlesDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Particles:MAKE PARTICLES:LLLF:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, Basic3DPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProBasic3DDebug.dll",
                                            "DBProBasic3DDebug.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProBasic3DDebug.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProBasic3DDebug.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Basic3D");
    EXPECT_EQ(desc->commandCount, 350u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProBasic3DDebug.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:Basic3D:LOAD OBJECT:SL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, GameFXPluginExposesV1Descriptor) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProGameFX.dll",
                                            "DBProGameFX.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProGameFX.dll";

    const DbpPluginDescriptor* desc =
        LoadV1DescriptorForAbiTest(mod, "DBProGameFX.dll");
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "GameFX");
    EXPECT_EQ(desc->commandCount, 50u);

    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProGameFX.dll", desc).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCallToken("DBP1:GameFX:ADD LIGHT MAP LIGHT:FFFFFFFFL:V");
    ASSERT_NE(cmd, nullptr);
    EXPECT_NE(cmd->invoke, nullptr);

    FreeLibrary(mod);
}

TEST(PluginDescriptorLiveTest, Basic3DAndGameFXCoexistInSamePluginManager) {
    HMODULE b3dMod = LoadNamedPluginForAbiTest("plugins/DBProBasic3DDebug.dll",
                                               "DBProBasic3DDebug.dll");
    ASSERT_NE(b3dMod, nullptr) << "Failed to load DBProBasic3DDebug.dll";

    HMODULE gfxMod = LoadNamedPluginForAbiTest("plugins/DBProGameFX.dll",
                                               "DBProGameFX.dll");
    ASSERT_NE(gfxMod, nullptr) << "Failed to load DBProGameFX.dll";

    const DbpPluginDescriptor* b3dDesc =
        LoadV1DescriptorForAbiTest(b3dMod, "DBProBasic3DDebug.dll");
    ASSERT_NE(b3dDesc, nullptr);

    const DbpPluginDescriptor* gfxDesc =
        LoadV1DescriptorForAbiTest(gfxMod, "DBProGameFX.dll");
    ASSERT_NE(gfxDesc, nullptr);

    dbp::plugin::PluginManager mgr;
    // Register Basic3D
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProBasic3DDebug.dll", b3dDesc,
                                       dbp::plugin::DuplicateKeywordPolicy::Ignore).has_value());

    // Register GameFX (which shares 21 static commands with Basic3D)
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProGameFX.dll", gfxDesc,
                                       dbp::plugin::DuplicateKeywordPolicy::Ignore).has_value());
    EXPECT_EQ(mgr.PluginCount(), 2u);

    // Verify overloads for MAKE STATIC OBJECT: Basic3D ("L") vs GameFX ("LLLLL")
    const DbpCommandDesc* b3dMake = mgr.ResolveCommandExact("MAKE STATIC OBJECT", "L");
    const DbpCommandDesc* gfxMake = mgr.ResolveCommandExact("MAKE STATIC OBJECT", "LLLLL");
    ASSERT_NE(b3dMake, nullptr);
    ASSERT_NE(gfxMake, nullptr);
    EXPECT_NE(b3dMake, gfxMake);
    EXPECT_EQ(b3dMake->paramSig, std::string("L"));
    EXPECT_EQ(gfxMake->paramSig, std::string("LLLLL"));

    // Verify call tokens resolve to their respective plugins
    const DbpCommandDesc* b3dDelete = mgr.ResolveCallToken("DBP1:Basic3D:DELETE STATIC OBJECTS::V");
    const DbpCommandDesc* gfxDelete = mgr.ResolveCallToken("DBP1:GameFX:DELETE STATIC OBJECTS::V");
    ASSERT_NE(b3dDelete, nullptr);
    ASSERT_NE(gfxDelete, nullptr);

    FreeLibrary(b3dMod);
    FreeLibrary(gfxMod);
}

// --- Slice 6 (RED): command-address resolution for EXE reference patching -
// Legacy stored strings resolve through the legacy lookup untouched; v1
// tokens resolve through the manager and request a thunk; anything else is
// a typed error. Pure logic — no disk, no executable memory.
namespace {

const DbpCommandDesc kResolveCommands[] = {
    {"CLOSE FILE", "L", kDbpVoid, "File Number", &TestInvoke, 0, 0},
    {"READ BYTE", "LL", kDbpInt32, "File Number, Variable", &TestInvoke,
     kDbpFlagByRefOut, 2},
};

const DbpPluginDescriptor kResolveDescriptor = {
    DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION, "DBProFile", 1,
    2, kResolveCommands, nullptr, nullptr};

} // namespace

TEST(ResolveAddressTest, LegacyStringUsesLegacyLookup) {
    const dbp::plugin::PluginManager mgr;
    auto legacy = [](const std::string& name) -> uintptr_t {
        return name == "?CloseFile@@YAXH@Z" ? 0x1234u : 0u;
    };
    auto thunk = [](const DbpCommandDesc&, std::string&) -> uintptr_t {
        ADD_FAILURE() << "thunk must not be requested for legacy strings";
        return 0;
    };

    auto hit = dbp::plugin::ResolveCommandAddress(
        mgr, "?CloseFile@@YAXH@Z", legacy, thunk);
    EXPECT_EQ(hit.kind, dbp::plugin::AddressKind::Legacy);
    EXPECT_EQ(hit.address, 0x1234u);

    auto miss = dbp::plugin::ResolveCommandAddress(
        mgr, "?Nope@@YAXXZ", legacy, thunk);
    EXPECT_EQ(miss.kind, dbp::plugin::AddressKind::Error);
    EXPECT_EQ(miss.address, 0u);
}

TEST(ResolveAddressTest, UnregisteredTokenErrorsWithoutLegacyFallback) {
    const dbp::plugin::PluginManager mgr;
    bool legacyCalled = false;
    auto legacy = [&legacyCalled](const std::string&) -> uintptr_t {
        legacyCalled = true;
        return 0x9999u;
    };
    auto thunk = [](const DbpCommandDesc&, std::string&) -> uintptr_t {
        return 0;
    };

    auto result = dbp::plugin::ResolveCommandAddress(
        mgr, "DBP1:DBProFile:CLOSE FILE:L:V", legacy, thunk);
    EXPECT_EQ(result.kind, dbp::plugin::AddressKind::Error);
    EXPECT_FALSE(legacyCalled);

    auto malformed = dbp::plugin::ResolveCommandAddress(
        mgr, "DBP1:DBProFile:CLOSE FILE", legacy, thunk);
    EXPECT_EQ(malformed.kind, dbp::plugin::AddressKind::Error);
    EXPECT_FALSE(legacyCalled);
}

TEST(ResolveAddressTest, RegisteredTokenRequestsThunk) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(
        mgr.RegisterDescriptor("DBProFileDebug.dll", &kResolveDescriptor).has_value());
    const DbpCommandDesc* seen = nullptr;
    auto legacy = [](const std::string&) -> uintptr_t { return 0; };
    auto thunk = [&seen](const DbpCommandDesc& cmd, std::string&) -> uintptr_t {
        seen = &cmd;
        return 0x5678u;
    };

    auto result = dbp::plugin::ResolveCommandAddress(
        mgr, "DBP1:DBProFile:CLOSE FILE:L:V", legacy, thunk);
    EXPECT_EQ(result.kind, dbp::plugin::AddressKind::Thunk);
    EXPECT_EQ(result.address, 0x5678u);
    ASSERT_NE(seen, nullptr);
    EXPECT_STREQ(seen->keyword, "CLOSE FILE");
}

TEST(ResolveAddressTest, ThunkFailureBecomesTypedError) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(
        mgr.RegisterDescriptor("DBProFileDebug.dll", &kResolveDescriptor).has_value());
    auto legacy = [](const std::string&) -> uintptr_t { return 0; };
    auto thunk = [](const DbpCommandDesc&, std::string& detail) -> uintptr_t {
        detail = "out of executable memory";
        return 0;
    };

    auto result = dbp::plugin::ResolveCommandAddress(
        mgr, "DBP1:DBProFile:CLOSE FILE:L:V", legacy, thunk);
    EXPECT_EQ(result.kind, dbp::plugin::AddressKind::Error);
    EXPECT_NE(result.detail.find("out of executable memory"), std::string::npos);
}

TEST(ResolveAddressTest, ByRefCommandIsNotThunkCompatible) {
    EXPECT_TRUE(dbp::plugin::IsThunkCompatible(kResolveCommands[0]));
    EXPECT_FALSE(dbp::plugin::IsThunkCompatible(kResolveCommands[1]));
}

TEST(ResolveAddressTest, UntypedExtraSlotIsThunkCompatible) {
    DbpCommandDesc callDll = {"CALL DLL", "LSX", kDbpVoid, "", &TestInvoke, 0};
    EXPECT_TRUE(dbp::plugin::IsThunkCompatible(callDll));
}

// --- Slice 12 (RED): v1 lifecycle surface on the real Core DLL ---------------
//
// The boot gate: every entry point EXEBlock resolves through CoreRuntimeApi
// (plus the two security-code functions) must exist under an undecorated
// name. Before the Core migration this fails at GetProcAddress.
TEST(CoreV1ExportsLiveTest, CoreExposesPlainLifecycleExports) {
    HMODULE mod = LoadNamedPluginForAbiTest("plugins/DBProCore.dll",
                                            "DBProCore.dll");
    ASSERT_NE(mod, nullptr) << "Failed to load DBProCore.dll";

    static const char* const kExports[] = {
        "DbpCore_PassCmdLineHandlerPtr",
        "DbpCore_PassErrorHandlerPtr",
        "DbpCore_PassEscapePtr",
        "DbpCore_PassBreakOutPtr",
        "DbpCore_PassDataStatementPtr",
        "DbpCore_PassStructurePatterns",
        "DbpCore_PassDLLs",
        "DbpCore_ConstructDLLs",
        "DbpCore_GetGlobPtr",
        "DbpCore_InitDisplay",
        "DbpCore_CloseDisplay",
        "DbpCore_CreateVariableSpace",
        "DbpCore_DeleteVariableSpace",
        "DbpCore_CreateDataSpace",
        "DbpCore_DeleteDataSpace",
        "DbpCore_DeleteSingleVariableAllocation",
        "DbpCore_UnDimDD",
        "DbpCore_Sync",
        "DbpCore_GetSecurityCode",
        "DbpCore_WipeSecurityCode",
    };
    for (const char* name : kExports) {
        EXPECT_NE(GetProcAddress(mod, name), nullptr) << name;
    }

    // Behavioral proof: the plain alias must forward bit-exactly to the
    // mangled implementation (same address family would prove nothing —
    // the alias is a trampoline by design, so compare RETURN VALUES of a
    // side-effect-free getter through both spellings).
    using GetSecurityCodeFn = int (*)();
    auto plainCode = reinterpret_cast<GetSecurityCodeFn>(
        GetProcAddress(mod, "DbpCore_GetSecurityCode"));
    auto legacyCode = reinterpret_cast<GetSecurityCodeFn>(
        GetProcAddress(mod, "?GetSecurityCode@@YAHXZ"));
    ASSERT_NE(plainCode, nullptr);
    ASSERT_NE(legacyCode, nullptr);
    EXPECT_EQ(plainCode(), legacyCode());

    FreeLibrary(mod);
}

// --- Slice 19 (RED): CEXEBlock bridges a canonical token to a sealed thunk
//
// Every unit in the chain is proven in isolation (ResolveCommandAddress
// with lambdas, real thunk emission + execution, host adapters), but no
// test drives CEXEBlock::{RegisterV1Descriptor, BuildV1HostServices,
// ResolveExeCommandAddress, EmitCommandThunk} together. This test feeds a
// real migrated DLL through the real boot-time wiring and demands: the
// legacy spelling still resolves to the legacy export, the canonical
// token resolves to a distinct sealed-thunk address, and an unknown
// token fails closed with v1 detail. The thunk is never CALLED (that
// would execute real plugin code on synthetic args); dispatch itself is
// proven by PluginThunkTest.
// g_pGlob lives in EXEBlock.cpp with external linkage; this test borrows
// it through an RAII guard. Declared at global scope: inside an anonymous
// namespace it would gain internal linkage and never bind (C7631).
extern GlobStruct* g_pGlob;

namespace {

void ExeV1LinkTestCreateString(DWORD_PTR*, DWORD) {
    // Stub core string allocator: satisfies MakeHostServices so the host
    // reaches ready. Never invoked on this path (CLOSE FILE takes an int,
    // returns void; no string crosses the boundary).
}

struct ExeV1LinkGlobGuard {
    GlobStruct* saved = nullptr;
    explicit ExeV1LinkGlobGuard(GlobStruct* fake) : saved(g_pGlob) { g_pGlob = fake; }
    ~ExeV1LinkGlobGuard() { g_pGlob = saved; }
};

} // namespace

TEST(ExeV1LinkTest, CanonicalTokenResolvesToSealedThunkAndLegacyStillWorks) {
    HMODULE file = LoadNamedPluginForAbiTest("plugins/DBProFileDebug.dll",
                                             "DBProFileDebug.dll");
    ASSERT_NE(file, nullptr) << "Failed to load DBProFileDebug.dll";

    GlobStruct fake{};
    fake.CreateDeleteString = &ExeV1LinkTestCreateString;
    ExeV1LinkGlobGuard guard(&fake);

    CEXEBlock exe;
    LPSTR err = nullptr;
    ASSERT_TRUE(exe.RegisterV1Descriptor("DBProFileDebug.dll", file, &err)) << err;
    exe.BuildV1HostServices();

    const uintptr_t legacyExport =
        reinterpret_cast<uintptr_t>(GetProcAddress(file, "?CloseFile@@YAXH@Z"));
    ASSERT_NE(legacyExport, 0u);

    // Legacy spelling: unchanged behavior, straight to the legacy export.
    const uintptr_t legacy =
        exe.ResolveExeCommandAddress("?CloseFile@@YAXH@Z", file, 1, &err);
    EXPECT_EQ(legacy, legacyExport);

    // Canonical token: a thunk address, never the legacy export.
    const uintptr_t thunk =
        exe.ResolveExeCommandAddress("DBP1:File:CLOSE FILE:L:V", file, 1, &err);
    EXPECT_NE(thunk, 0u) << err;
    EXPECT_NE(thunk, legacyExport);

    // Unknown token: fail closed with v1 detail, no crash, no legacy probe.
    err = nullptr;
    const uintptr_t miss =
        exe.ResolveExeCommandAddress("DBP1:File:NO SUCH CMD::V", file, 1, &err);
    EXPECT_EQ(miss, 0u);
    ASSERT_NE(err, nullptr);
    EXPECT_NE(std::string(err).find("unresolved"), std::string::npos) << err;
    delete[] err;

    FreeLibrary(file);
}
