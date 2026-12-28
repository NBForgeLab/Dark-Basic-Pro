// test_system_calldll.cpp
// Regression and ABI tests for DBProSystemDebug.dll CallDLL/CallDLLX/
// CallDLL64/CallDLLX64, CallDLL_Param/CallDLL_Param64, asm_dynamic_call_typed,
// and DLLLoad/DLLDelete/DLLExist/DLLCallExist.
//
// Env override (optional):
//   DBP_SYSTEM_DLL_PATH - path to DBProSystemDebug.dll

#include <gtest/gtest.h>
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "DbpPluginAbi.h"
#include "cruntimeerrors.h"
#include "globstruct.h"

namespace fs = std::filesystem;

namespace {

constexpr DWORD_PTR kSentinelRet64 = 0x123456789ABCDEF0ULL;
constexpr uintptr_t kHighArg64 = 0xFEDCBA9876543210ULL;

uint64_t BitCastDouble(double v) {
    uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

uint64_t BitCastFloat(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return static_cast<uint64_t>(bits);
}

void NoopUpdateFilename(LPSTR) {}
void NoopDecrypt(LPSTR) {}
void NoopEncrypt(LPSTR) {}
void TestCreateDeleteString(DWORD_PTR* pdwPtr, DWORD dwSize) {
    if (!pdwPtr) return;
    if (*pdwPtr) {
        HeapFree(GetProcessHeap(), 0, reinterpret_cast<LPVOID>(*pdwPtr));
        *pdwPtr = 0;
    }
    if (dwSize > 0) {
        *pdwPtr = reinterpret_cast<DWORD_PTR>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, dwSize));
    }
}

fs::path ResolveSystemDllPath() {
    if (const char* overridePath = std::getenv("DBP_SYSTEM_DLL_PATH");
        overridePath && *overridePath) {
        return fs::path(overridePath);
    }
    // CTest and direct runs can have different working directories.
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (length && length < MAX_PATH) {
        const auto sibling = fs::path(executable).parent_path() / "plugins" / "DBProSystemDebug.dll";
        if (fs::is_regular_file(sibling))
            return sibling;
    }
    const fs::path candidates[] = {
        fs::path("plugins") / "DBProSystemDebug.dll",
        fs::path("DBProSystemDebug.dll"),
    };
    for (const auto& candidate : candidates) {
        if (fs::exists(candidate)) {
            return fs::absolute(candidate);
        }
    }
    return candidates[0];
}

}  // namespace

extern "C" {

__declspec(dllexport) DWORD_PTR DbpTestSys_Ret0() {
    return kSentinelRet64;
}

__declspec(dllexport) DWORD_PTR DbpTestSys_Sum10Dword(
    DWORD a0, DWORD a1, DWORD a2, DWORD a3, DWORD a4,
    DWORD a5, DWORD a6, DWORD a7, DWORD a8, DWORD a9) {
    uint64_t sum = 0;
    const DWORD vals[10] = {a0, a1, a2, a3, a4, a5, a6, a7, a8, a9};
    for (int i = 0; i < 10; ++i) {
        sum += static_cast<uint64_t>(vals[i]) * static_cast<uint64_t>(i + 1);
    }
    return static_cast<DWORD_PTR>(sum);
}

__declspec(dllexport) DWORD_PTR DbpTestSys_Sum16Dword(
    DWORD a0, DWORD a1, DWORD a2, DWORD a3,
    DWORD a4, DWORD a5, DWORD a6, DWORD a7,
    DWORD a8, DWORD a9, DWORD a10, DWORD a11,
    DWORD a12, DWORD a13, DWORD a14, DWORD a15) {
    uint64_t sum = 0;
    const DWORD vals[16] = {
        a0, a1, a2, a3, a4, a5, a6, a7,
        a8, a9, a10, a11, a12, a13, a14, a15
    };
    for (int i = 0; i < 16; ++i) {
        sum += static_cast<uint64_t>(vals[i]) * static_cast<uint64_t>(i + 1);
    }
    return static_cast<DWORD_PTR>(sum);
}

__declspec(dllexport) DWORD_PTR DbpTestSys_CheckPtrAndHigh64(
    const char* ptr, uintptr_t highVal) {
    if (!ptr || std::strcmp(ptr, "dbp_x64_ok") != 0) {
        return 0;
    }
    return static_cast<DWORD_PTR>(highVal == kHighArg64 ? kSentinelRet64 : 0);
}

__declspec(dllexport) DWORD_PTR DbpTestSys_Sum16U64(
    uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
    uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7,
    uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11,
    uintptr_t a12, uintptr_t a13, uintptr_t a14, uintptr_t a15) {
    if (a0 != kHighArg64 || a15 != (kHighArg64 ^ 0x0FULL)) {
        return 0;
    }
    return static_cast<DWORD_PTR>(
        a1 ^ a2 ^ a3 ^ a4 ^ a5 ^ a6 ^ a7 ^
        a8 ^ a9 ^ a10 ^ a11 ^ a12 ^ a13 ^ a14);
}

__declspec(dllexport) DWORD_PTR DbpTestSys_MixedTyped(
    uintptr_t i0, float f1, double d2, uintptr_t i3,
    float f4, double d5) {
    double f4d = static_cast<double>(f4);
    const double total = static_cast<double>(i0) + static_cast<double>(f1) +
                         d2 + static_cast<double>(i3) + f4d + d5;
    return static_cast<DWORD_PTR>(static_cast<uint64_t>(total * 100.0 + 0.5));
}

}  // extern "C"

namespace {

class SystemCallDllFixture : public ::testing::Test {
protected:
    using FnConstructor = void (*)();
    using FnDestructor = void (*)();
    using FnSetErrorHandler = void (*)(LPVOID);
    using FnPassCoreData = void (*)(LPVOID);
    using FnDllLoad = void (*)(DWORD_PTR, int);
    using FnDllDelete = void (*)(int);
    using FnDllExist = int (*)(int);
    using FnDllCallExist = int (*)(int, DWORD_PTR);
    using FnCallDll0 = DWORD_PTR (*)(int, DWORD_PTR);
    using FnCallDll10 = DWORD_PTR (*)(int, DWORD_PTR, DWORD, DWORD, DWORD, DWORD, DWORD,
                                      DWORD, DWORD, DWORD, DWORD, DWORD);
    using FnCallDllX = DWORD_PTR (*)(int, DWORD_PTR, DWORD_PTR, DWORD);
    using FnCallDll64_2 = DWORD_PTR (*)(int, DWORD_PTR, DWORD_PTR, DWORD_PTR);
    using FnCallDllX64 = DWORD_PTR (*)(int, DWORD_PTR, const uintptr_t*, DWORD);
    using FnCallDllParam = DWORD_PTR (*)(int, LPSTR, int, DWORD*);
    using FnCallDllParam64 = DWORD_PTR (*)(int, LPSTR, int, const uintptr_t*);
    using FnAsmDynamicCallTyped = DWORD_PTR (__cdecl*)(void*, const uintptr_t*, int, uint32_t, uint32_t);
    using FnGetDescriptor = const DbpPluginDescriptor* (*)();

    HMODULE hMod = nullptr;
    CRuntimeErrorHandler errHandler{0};
    GlobStruct glob{};
    std::string selfExePath;

    FnConstructor pConstructor = nullptr;
    FnDestructor pDestructor = nullptr;
    FnSetErrorHandler pSetErrorHandler = nullptr;
    FnPassCoreData pPassCoreData = nullptr;
    FnDllLoad pDllLoad = nullptr;
    FnDllDelete pDllDelete = nullptr;
    FnDllExist pDllExist = nullptr;
    FnDllCallExist pDllCallExist = nullptr;
    FnCallDll0 pCallDll0 = nullptr;
    FnCallDll10 pCallDll10 = nullptr;
    FnCallDllX pCallDllX = nullptr;
    FnCallDll64_2 pCallDll64_2 = nullptr;
    FnCallDllX64 pCallDllX64 = nullptr;
    FnCallDllParam pCallDllParam = nullptr;
    FnCallDllParam64 pCallDllParam64 = nullptr;
    FnAsmDynamicCallTyped pAsmDynamicCallTyped = nullptr;
    FnGetDescriptor pGetDescriptor = nullptr;

    void ClearError() { errHandler.dwErrorCode = 0; }

    void SetUp() override {
        const fs::path dllPath = ResolveSystemDllPath();
        ASSERT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();
        hMod = LoadLibraryA(dllPath.string().c_str());
        ASSERT_NE(hMod, nullptr) << "LoadLibrary failed for " << dllPath.string();

        pConstructor = reinterpret_cast<FnConstructor>(GetProcAddress(hMod, "?Constructor@@YAXXZ"));
        pDestructor = reinterpret_cast<FnDestructor>(GetProcAddress(hMod, "?Destructor@@YAXXZ"));
        pSetErrorHandler = reinterpret_cast<FnSetErrorHandler>(GetProcAddress(hMod, "?SetErrorHandler@@YAXPEAX@Z"));
        pPassCoreData = reinterpret_cast<FnPassCoreData>(GetProcAddress(hMod, "?PassCoreData@@YAXPEAX@Z"));
        pDllLoad = reinterpret_cast<FnDllLoad>(GetProcAddress(hMod, "?DLLLoad@@YAX_KH@Z"));
        pDllDelete = reinterpret_cast<FnDllDelete>(GetProcAddress(hMod, "?DLLDelete@@YAXH@Z"));
        pDllExist = reinterpret_cast<FnDllExist>(GetProcAddress(hMod, "?DLLExist@@YAHH@Z"));
        pDllCallExist = reinterpret_cast<FnDllCallExist>(GetProcAddress(hMod, "?DLLCallExist@@YAHH_K@Z"));
        pCallDll0 = reinterpret_cast<FnCallDll0>(GetProcAddress(hMod, "?CallDLL@@YA_KH_K@Z"));
        pCallDll10 = reinterpret_cast<FnCallDll10>(GetProcAddress(hMod, "?CallDLL@@YA_KH_KKKKKKKKKKK@Z"));
        pCallDllX = reinterpret_cast<FnCallDllX>(GetProcAddress(hMod, "?CallDLLX@@YA_KH_K0K@Z"));
        pCallDll64_2 = reinterpret_cast<FnCallDll64_2>(GetProcAddress(hMod, "?CallDLL64@@YA_KH_K00@Z"));
        pCallDllX64 = reinterpret_cast<FnCallDllX64>(GetProcAddress(hMod, "?CallDLLX64@@YA_KH_KPEB_KK@Z"));
        pCallDllParam = reinterpret_cast<FnCallDllParam>(GetProcAddress(hMod, "?CallDLL_Param@@YA_KHPEADHPEAK@Z"));
        pCallDllParam64 = reinterpret_cast<FnCallDllParam64>(GetProcAddress(hMod, "?CallDLL_Param64@@YA_KHPEADHPEB_K@Z"));
        pAsmDynamicCallTyped = reinterpret_cast<FnAsmDynamicCallTyped>(GetProcAddress(hMod, "asm_dynamic_call_typed"));
        pGetDescriptor = reinterpret_cast<FnGetDescriptor>(GetProcAddress(hMod, "Dbp_GetPluginDescriptor"));

        ASSERT_NE(pConstructor, nullptr);
        ASSERT_NE(pDestructor, nullptr);
        ASSERT_NE(pSetErrorHandler, nullptr);
        ASSERT_NE(pPassCoreData, nullptr);
        ASSERT_NE(pDllLoad, nullptr);
        ASSERT_NE(pDllDelete, nullptr);
        ASSERT_NE(pDllExist, nullptr);
        ASSERT_NE(pDllCallExist, nullptr);
        ASSERT_NE(pCallDll0, nullptr);
        ASSERT_NE(pCallDll10, nullptr);
        ASSERT_NE(pCallDllX, nullptr);
        ASSERT_NE(pCallDll64_2, nullptr);
        ASSERT_NE(pCallDllX64, nullptr);
        ASSERT_NE(pCallDllParam, nullptr);
        ASSERT_NE(pCallDllParam64, nullptr);
        ASSERT_NE(pAsmDynamicCallTyped, nullptr);
        ASSERT_NE(pGetDescriptor, nullptr);

        glob = {};
        glob.CreateDeleteString = reinterpret_cast<PTR_FuncCreateStr>(TestCreateDeleteString);
        glob.UpdateFilenameFromVirtualTable = NoopUpdateFilename;
        glob.Decrypt = NoopDecrypt;
        glob.Encrypt = NoopEncrypt;

        pConstructor();
        pSetErrorHandler(&errHandler);
        pPassCoreData(&glob);

        char buf[MAX_PATH] = {};
        ASSERT_GT(GetModuleFileNameA(nullptr, buf, MAX_PATH), 0u);
        selfExePath = buf;
    }

    void TearDown() override {
        if (pDestructor) {
            pDestructor();
        }
        if (hMod) {
            FreeLibrary(hMod);
            hMod = nullptr;
        }
    }

    void LoadSelfIntoSlot(int slot) {
        ClearError();
        pDllLoad(reinterpret_cast<DWORD_PTR>(selfExePath.c_str()), slot);
        ASSERT_EQ(pDllExist(slot), 1) << "Failed to load self module: " << selfExePath;
        ASSERT_EQ(errHandler.dwErrorCode, 0u);
    }
};

TEST_F(SystemCallDllFixture, LegacyCallDllExportsRemainPresent) {
    static const char* const kExpectedExports[] = {
        "?CallDLL@@YA_KH_K@Z",
        "?CallDLL@@YA_KH_KK@Z",
        "?CallDLL@@YA_KH_KKK@Z",
        "?CallDLL@@YA_KH_KKKK@Z",
        "?CallDLL@@YA_KH_KKKKK@Z",
        "?CallDLL@@YA_KH_KKKKKK@Z",
        "?CallDLL@@YA_KH_KKKKKKK@Z",
        "?CallDLL@@YA_KH_KKKKKKKK@Z",
        "?CallDLL@@YA_KH_KKKKKKKKK@Z",
        "?CallDLL@@YA_KH_KKKKKKKKKK@Z",
        "?CallDLL@@YA_KH_KKKKKKKKKKK@Z",
        "?_CallDLL@@YAXH_K@Z",
        "?_CallDLL@@YAXH_KK@Z",
        "?_CallDLL@@YAXH_KKK@Z",
        "?_CallDLL@@YAXH_KKKK@Z",
        "?_CallDLL@@YAXH_KKKKK@Z",
        "?_CallDLL@@YAXH_KKKKKK@Z",
        "?_CallDLL@@YAXH_KKKKKKK@Z",
        "?_CallDLL@@YAXH_KKKKKKKK@Z",
        "?_CallDLL@@YAXH_KKKKKKKKK@Z",
        "?_CallDLL@@YAXH_KKKKKKKKKK@Z",
        "?_CallDLL@@YAXH_KKKKKKKKKKK@Z",
        "?CallDLLX@@YA_KH_K0K@Z",
    };
    for (const char* name : kExpectedExports) {
        EXPECT_NE(GetProcAddress(hMod, name), nullptr) << "Missing export: " << name;
    }
}

TEST_F(SystemCallDllFixture, DllLifecycleAndBoundsValidation) {
    ClearError();
    EXPECT_EQ(pDllExist(0), 0);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLINDEXINVALID));

    ClearError();
    EXPECT_EQ(pDllExist(256), 0);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLINDEXINVALID));

    ClearError();
    pDllDelete(1);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLNOTEXIST));

    ClearError();
    EXPECT_EQ(pDllCallExist(1, 0), 0);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    std::string tooLong(_MAX_PATH + 32, 'a');
    ClearError();
    pDllLoad(reinterpret_cast<DWORD_PTR>(tooLong.c_str()), 1);
    EXPECT_EQ(pDllExist(1), 0);

    LoadSelfIntoSlot(1);
    EXPECT_EQ(pDllCallExist(1, 0), 0);
    EXPECT_EQ(pDllCallExist(1, reinterpret_cast<DWORD_PTR>("DbpTestSys_Ret0")), 1);

    ClearError();
    pDllLoad(reinterpret_cast<DWORD_PTR>(selfExePath.c_str()), 1);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLALREADYEXISTS));

    ClearError();
    EXPECT_EQ(pCallDll0(1, 0), 0u);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED));

    ClearError();
    pDllDelete(1);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);
    EXPECT_EQ(pDllExist(1), 0);
}

TEST_F(SystemCallDllFixture, CallDllAndCallDllXPassArgsAndPreserve64BitReturn) {
    LoadSelfIntoSlot(1);

    ClearError();
    EXPECT_EQ(pCallDll0(1, reinterpret_cast<DWORD_PTR>("DbpTestSys_Ret0")), kSentinelRet64);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    ClearError();
    EXPECT_EQ(pCallDll10(1, reinterpret_cast<DWORD_PTR>("DbpTestSys_Sum10Dword"),
                         1, 2, 3, 4, 5, 6, 7, 8, 9, 10),
              385u);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    ClearError();
    EXPECT_EQ(pCallDllX(1, reinterpret_cast<DWORD_PTR>("DbpTestSys_Ret0"), 0, 0),
              kSentinelRet64);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    DWORD args16[16] = {};
    uint64_t expected = 0;
    for (int i = 0; i < 16; ++i) {
        args16[i] = static_cast<DWORD>(i + 1);
        expected += static_cast<uint64_t>(args16[i]) * static_cast<uint64_t>(i + 1);
    }
    ClearError();
    EXPECT_EQ(pCallDllX(1, reinterpret_cast<DWORD_PTR>("DbpTestSys_Sum16Dword"),
                        reinterpret_cast<DWORD_PTR>(args16), 16),
              static_cast<DWORD_PTR>(expected));
    EXPECT_EQ(errHandler.dwErrorCode, 0u);
}

TEST_F(SystemCallDllFixture, CallDll64AndCallDllX64PreserveFull64BitPointersAndValues) {
    LoadSelfIntoSlot(1);

    char stackTag[] = "dbp_x64_ok";
    ASSERT_GT(reinterpret_cast<uintptr_t>(stackTag), 0xFFFFFFFFULL);

    ClearError();
    EXPECT_EQ(pCallDll64_2(1, reinterpret_cast<DWORD_PTR>("DbpTestSys_CheckPtrAndHigh64"),
                           reinterpret_cast<DWORD_PTR>(stackTag), kHighArg64),
              kSentinelRet64);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    uintptr_t args64[16] = {};
    uintptr_t expectedXor = 0;
    args64[0] = kHighArg64;
    args64[15] = kHighArg64 ^ 0x0FULL;
    for (int i = 1; i <= 14; ++i) {
        args64[i] = (0xA000000000000000ULL | static_cast<uintptr_t>(i));
        expectedXor ^= args64[i];
    }
    ClearError();
    EXPECT_EQ(pCallDllX64(1, reinterpret_cast<DWORD_PTR>("DbpTestSys_Sum16U64"), args64, 16),
              static_cast<DWORD_PTR>(expectedXor));
    EXPECT_EQ(errHandler.dwErrorCode, 0u);
}

TEST_F(SystemCallDllFixture, CallDllXAndParam64ValidateArgCountAndPointerConsistently) {
    char fn[] = "DbpTestSys_Ret0";

    // Invalid arg counts and null data pointer must report RUNTIMEERROR_SYSDLLCALLFAILED
    // consistently across CallDLLX, CallDLLX64, CallDLL_Param, and CallDLL_Param64,
    // including when dllid is invalid (999) or unloaded (1) and when DWORD has high bit set.
    const DWORD badCounts[] = {17u, 0x80000000u, 0xFFFFFFFFu};
    for (DWORD bad : badCounts) {
        ClearError();
        EXPECT_EQ(pCallDllX(999, reinterpret_cast<DWORD_PTR>(fn), 0, bad), 0u);
        EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED))
            << "CallDLLX(999, bad=" << bad << ")";

        ClearError();
        EXPECT_EQ(pCallDllX64(999, reinterpret_cast<DWORD_PTR>(fn), nullptr, bad), 0u);
        EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED))
            << "CallDLLX64(999, bad=" << bad << ")";

        ClearError();
        EXPECT_EQ(pCallDllX64(1, reinterpret_cast<DWORD_PTR>(fn), nullptr, bad), 0u);
        EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED))
            << "CallDLLX64(1 unloaded, bad=" << bad << ")";
    }

    ClearError();
    EXPECT_EQ(pCallDllParam(1, fn, -1, nullptr), 0u);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED));

    ClearError();
    EXPECT_EQ(pCallDllParam64(999, fn, -1, nullptr), 0u);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED));

    ClearError();
    EXPECT_EQ(pCallDllParam64(1, fn, 1, nullptr), 0u);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED));

    ClearError();
    EXPECT_EQ(pCallDllX64(1, reinterpret_cast<DWORD_PTR>(fn), nullptr, 1), 0u);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED));
}

TEST_F(SystemCallDllFixture, AsmDynamicCallTypedHandlesFloatDoubleAndGuardsBounds) {
    const uintptr_t args[6] = {
        10u,
        BitCastFloat(2.5f),
        BitCastDouble(3.25),
        4u,
        BitCastFloat(1.5f),
        BitCastDouble(0.75),
    };
    const uint32_t floatMask = (1u << 1) | (1u << 4);
    const uint32_t doubleMask = (1u << 2) | (1u << 5);

    const DWORD_PTR got = pAsmDynamicCallTyped(
        reinterpret_cast<void*>(&DbpTestSys_MixedTyped),
        args, 6, floatMask, doubleMask);
    EXPECT_EQ(got, 2200u);

    EXPECT_EQ(pAsmDynamicCallTyped(nullptr, args, 0, 0, 0), 0u);
    EXPECT_EQ(pAsmDynamicCallTyped(reinterpret_cast<void*>(&DbpTestSys_Ret0), nullptr, 1, 0, 0), 0u);
    EXPECT_EQ(pAsmDynamicCallTyped(reinterpret_cast<void*>(&DbpTestSys_Ret0), args, -1, 0, 0), 0u);
    EXPECT_EQ(pAsmDynamicCallTyped(reinterpret_cast<void*>(&DbpTestSys_Ret0), args, 17, 0, 0), 0u);
}

TEST_F(SystemCallDllFixture, V1DescriptorCallDllXRejectsNegativeCount) {
    const DbpPluginDescriptor* desc = pGetDescriptor();
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(desc->commandCount, 47u);

    const DbpCommandDesc* callDllX = nullptr;
    for (uint32_t i = 0; i < desc->commandCount; ++i) {
        if (std::strcmp(desc->commands[i].keyword, "CALL DLL X") == 0) {
            callDllX = &desc->commands[i];
            break;
        }
    }
    ASSERT_NE(callDllX, nullptr);

    DbpValue args[4] = {};
    args[0].type = kDbpInt32;
    args[0].as.i32 = 999;
    args[1].type = kDbpString;
    args[1].as.str = reinterpret_cast<DbpStringHandle>("DbpTestSys_Ret0");
    args[2].type = kDbpAny;
    args[2].as.any = 0;
    args[3].type = kDbpInt32;
    args[3].as.i32 = -1;

    DbpValue ret = {};
    ClearError();
    EXPECT_EQ(callDllX->invoke(nullptr, args, &ret), kDbpOk);
    EXPECT_EQ(ret.as.any, 0u);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<DWORD>(RUNTIMEERROR_SYSDLLCALLFAILED));
}

}  // namespace
