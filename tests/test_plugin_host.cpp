#include <gtest/gtest.h>

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

#include "DbpPluginAbi.h"
#include "PluginHost.h"

// Slice 7 (RED): host-services construction. A fake legacy core (no DLLs,
// no globals) proves the adapters translate allocation, release, and error
// reporting exactly. Must fail to compile until PluginHost.h exists.

namespace {

struct FakeCore {
    static uint64_t lastSize;
    static uint32_t calls;
    static char buffer[256];

    static void CreateDeleteString(uint64_t* handle, uint32_t size) {
        ++calls;
        lastSize = size;
        if (size == 0) {
            *handle = 0; // legacy release contract
            return;
        }
        *handle = reinterpret_cast<uint64_t>(&buffer[0]);
    }

    static void Reset() {
        lastSize = 0;
        calls = 0;
        std::memset(buffer, 0, sizeof(buffer));
    }
};

uint64_t FakeCore::lastSize = 0;
uint32_t FakeCore::calls = 0;
char FakeCore::buffer[256] = {};

struct FakeReport {
    static int32_t code;
    static char message[256];
    static void* contextSeen;

    static void Report(int32_t c, const char* msg, void* context) {
        code = c;
        contextSeen = context;
        const size_t len = std::strlen(msg != nullptr ? msg : "") + 1;
        const size_t copy = len < sizeof(message) ? len : sizeof(message);
        std::memcpy(message, msg != nullptr ? msg : "", copy);
        message[sizeof(message) - 1] = '\0';
    }

    static void Reset() {
        code = 0;
        contextSeen = nullptr;
        message[0] = '\0';
    }
};

int32_t FakeReport::code = 0;
char FakeReport::message[256] = {};
void* FakeReport::contextSeen = nullptr;

dbp::plugin::HostServicesResult MakeTestServices(void* reportContext) {
    dbp::plugin::PluginHostCore* core = new dbp::plugin::PluginHostCore();
    core->createDelete = &FakeCore::CreateDeleteString;
    // NOTE: intentionally leaked in tests (process-lifetime host core,
    // mirroring the game-boot owner); the pointer itself is validated below.
    return dbp::plugin::MakeHostServices(core, &FakeReport::Report, reportContext);
}

} // namespace

TEST(PluginHostTest, BuildsVersionedServices) {
    FakeCore::Reset();
    FakeReport::Reset();
    int sink = 0;

    auto result = MakeTestServices(&sink);
    ASSERT_TRUE(result.ok) << result.detail;
    EXPECT_EQ(result.services.abiVersion, DBP_PLUGIN_ABI_VERSION);
    EXPECT_GE(result.services.structSize, sizeof(DbpHostServices));
    EXPECT_NE(result.services.createString, nullptr);
    EXPECT_NE(result.services.deleteString, nullptr);
    EXPECT_NE(result.services.reportError, nullptr);
}

TEST(PluginHostTest, CreateStringRoundtripsBytes) {
    FakeCore::Reset();
    FakeReport::Reset();
    int sink = 0;
    auto result = MakeTestServices(&sink);
    ASSERT_TRUE(result.ok) << result.detail;

    DbpStringHandle handle = 0;
    ASSERT_EQ(result.services.createString(result.services.context, &handle, "hi"),
              kDbpOk);
    EXPECT_NE(handle, 0u);
    EXPECT_EQ(FakeCore::lastSize, 3u); // "hi" + NUL
    EXPECT_STREQ(reinterpret_cast<const char*>(handle), "hi");
}

TEST(PluginHostTest, DeleteStringReleasesViaLegacyContract) {
    FakeCore::Reset();
    FakeReport::Reset();
    int sink = 0;
    auto result = MakeTestServices(&sink);
    ASSERT_TRUE(result.ok) << result.detail;

    DbpStringHandle handle = 0;
    ASSERT_EQ(result.services.createString(result.services.context, &handle, "x"),
              kDbpOk);
    const uint32_t callsAfterCreate = FakeCore::calls;
    ASSERT_EQ(result.services.deleteString(result.services.context, handle), kDbpOk);
    EXPECT_EQ(FakeCore::calls, callsAfterCreate + 1);
    EXPECT_EQ(FakeCore::lastSize, 0u);
}

TEST(PluginHostTest, NullInputsFailClosed) {
    FakeCore::Reset();
    FakeReport::Reset();
    int sink = 0;
    auto result = MakeTestServices(&sink);
    ASSERT_TRUE(result.ok) << result.detail;

    DbpStringHandle handle = 0;
    EXPECT_NE(result.services.createString(result.services.context, nullptr, "x"),
              kDbpOk);
    EXPECT_NE(result.services.createString(result.services.context, &handle, nullptr),
              kDbpOk);
    EXPECT_NE(result.services.createString(nullptr, &handle, "x"), kDbpOk);
    EXPECT_EQ(FakeCore::calls, 0u);
}

TEST(PluginHostTest, ReportErrorReachesContext) {
    FakeCore::Reset();
    FakeReport::Reset();
    int sink = 0;
    auto result = MakeTestServices(&sink);
    ASSERT_TRUE(result.ok) << result.detail;

    result.services.reportError(result.services.context, 7, "boom");
    EXPECT_EQ(FakeReport::code, 7);
    EXPECT_STREQ(FakeReport::message, "boom");
    EXPECT_EQ(FakeReport::contextSeen, &sink);
}

TEST(PluginHostTest, MissingCoreFailsFast) {
    dbp::plugin::PluginHostCore core; // null createDelete
    auto result = dbp::plugin::MakeHostServices(&core, &FakeReport::Report, nullptr);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.detail.empty());

    EXPECT_FALSE(dbp::plugin::MakeHostServices(nullptr, &FakeReport::Report, nullptr).ok);
}
