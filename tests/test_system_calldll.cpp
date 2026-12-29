// test_system_calldll.cpp
// Regression and ABI tests for DBProSystemDebug.dll CallDLL/CallDLLX/
// CallDLL64/CallDLLX64, CallDLL_Param/CallDLL_Param64, asm_dynamic_call_typed,
// and DLLLoad/DLLDelete/DLLExist/DLLCallExist.
//
// Env override (optional):
//   DBP_SYSTEM_DLL_PATH - path to DBProSystemDebug.dll

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dxdiag.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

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
// Matches real DBProCore.dll CreateSingleString: allocates fresh without freeing
// the previous pointer when dwSize > 0, and frees/zeroes only when dwSize == 0.
void TestCreateDeleteString(DWORD_PTR* pdwPtr, DWORD dwSize) {
    if (!pdwPtr) return;
    if (dwSize > 0) {
        *pdwPtr = reinterpret_cast<DWORD_PTR>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, dwSize));
    } else {
        if (*pdwPtr) {
            HeapFree(GetProcessHeap(), 0, reinterpret_cast<LPVOID>(*pdwPtr));
        }
        *pdwPtr = 0;
    }
}

std::vector<DWORD_PTR> g_trackedAllocPtrs;
std::vector<DWORD_PTR> g_trackedFreedPtrs;
std::vector<std::string> g_capturedPrints;

void TrackingCreateDeleteString(DWORD_PTR* pdwPtr, DWORD dwSize) {
    if (!pdwPtr) return;
    if (dwSize > 0) {
        *pdwPtr = reinterpret_cast<DWORD_PTR>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, dwSize));
        if (*pdwPtr) {
            g_trackedAllocPtrs.push_back(*pdwPtr);
        }
    } else {
        if (*pdwPtr) {
            g_trackedFreedPtrs.push_back(*pdwPtr);
            HeapFree(GetProcessHeap(), 0, reinterpret_cast<LPVOID>(*pdwPtr));
        }
        *pdwPtr = 0;
    }
}

struct RefCountTracker : public IUnknown {
    ULONG refs = 1;
    STDMETHODIMP QueryInterface(REFIID, void** ppv) override {
        if (ppv) *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override { return --refs; }
};

struct MockDxDiagContainer : public IDxDiagContainer {
    VARIANT value{};
    MockDxDiagContainer() { VariantInit(&value); }
    ~MockDxDiagContainer() { VariantClear(&value); }
    STDMETHODIMP QueryInterface(REFIID, void** ppv) override {
        if (ppv) *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 1; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP GetNumberOfChildContainers(DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP EnumChildContainerNames(DWORD, LPWSTR, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP GetChildContainer(LPCWSTR, IDxDiagContainer**) override { return E_NOTIMPL; }
    STDMETHODIMP GetNumberOfProps(DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP EnumPropNames(DWORD, LPWSTR, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP GetProp(LPCWSTR, VARIANT* pvarProp) override {
        if (!pvarProp) return E_POINTER;
        return VariantCopy(pvarProp, &value);
    }
};

std::string MakeUniqueTempName(const char* prefix) {
    static std::atomic<int> s_seq{0};
    return std::string(prefix) + "_" + std::to_string(GetCurrentProcessId()) +
           "_" + std::to_string(++s_seq);
}

void FailCreateDeleteString(DWORD_PTR* pdwPtr, DWORD) {
    if (pdwPtr) {
        *pdwPtr = 0;
    }
}

void CapturePrintString(LPSTR msg, bool) {
    if (msg) {
        g_capturedPrints.emplace_back(msg);
    }
}

bool CallVoidNoFault(void (*fn)()) noexcept {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallChecklistStringNoFault(DWORD_PTR (*fn)(DWORD_PTR, int),
                                DWORD_PTR dest,
                                int index,
                                DWORD_PTR* out) noexcept {
    __try {
        *out = fn(dest, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
}

std::string ReadRepoSourceFile(const char* relativePath) {
    const fs::path full = fs::path(DBP_TEST_SOURCE_ROOT) / relativePath;
    std::ifstream input(full, std::ios::binary);
    if (!input) {
        return {};
    }
    return {
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()
    };
}

std::string StripCommentsAndLiterals(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    for (size_t i = 0; i < src.size(); ++i) {
        if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
            while (i < src.size() && src[i] != '\n') ++i;
            if (i < src.size()) out += '\n';
            continue;
        }
        if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            ++i;
            continue;
        }
        // Raw string literal R"delim(...)delim"
        if (src[i] == 'R' && i + 1 < src.size() && src[i + 1] == '"' &&
            (i == 0 || (!std::isalnum(static_cast<unsigned char>(src[i - 1])) && src[i - 1] != '_'))) {
            const size_t delimStart = i + 2;
            const size_t openParen = src.find('(', delimStart);
            if (openParen != std::string::npos) {
                const std::string closing = ")" + src.substr(delimStart, openParen - delimStart) + "\"";
                const size_t closePos = src.find(closing, openParen + 1);
                out += "\"\"";
                i = (closePos == std::string::npos) ? (src.size() - 1) : (closePos + closing.size() - 1);
                continue;
            }
        }
        // Skip C++14 digit separators such as 1'000 or 0xFF'FF.
        if (src[i] == '\'' && i > 0 && std::isalnum(static_cast<unsigned char>(src[i - 1]))) {
            out += src[i];
            continue;
        }
        if (src[i] == '"' || src[i] == '\'') {
            const char quote = src[i++];
            out += quote;
            while (i < src.size() && src[i] != quote) {
                if (src[i] == '\\' && i + 1 < src.size()) {
                    ++i;
                }
                ++i;
            }
            if (i < src.size()) out += quote;
            continue;
        }
        out += src[i];
    }
    return out;
}

fs::path ResolveSiblingPluginPath(const char* envVar, const char* dllName) {
    if (envVar) {
        if (const char* overridePath = std::getenv(envVar);
            overridePath && *overridePath) {
            return fs::path(overridePath);
        }
    }
    // CTest and direct runs can have different working directories.
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (length && length < MAX_PATH) {
        const auto sibling = fs::path(executable).parent_path() / "plugins" / dllName;
        if (fs::is_regular_file(sibling))
            return sibling;
    }
    const fs::path candidates[] = {
        fs::path("plugins") / dllName,
        fs::path(dllName),
    };
    for (const auto& candidate : candidates) {
        if (fs::exists(candidate)) {
            return fs::absolute(candidate);
        }
    }
    return candidates[0];
}

fs::path ResolveSystemDllPath() {
    return ResolveSiblingPluginPath("DBP_SYSTEM_DLL_PATH", "DBProSystemDebug.dll");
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
    using FnExitPrompt = void (*)(DWORD_PTR, DWORD_PTR);
    using FnEmptyChecklist = void (*)();
    using FnChecklistString = DWORD_PTR (*)(DWORD_PTR, int);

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
    FnExitPrompt pExitPrompt = nullptr;
    FnEmptyChecklist pEmptyChecklist = nullptr;
    FnChecklistString pChecklistString = nullptr;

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
        pExitPrompt = reinterpret_cast<FnExitPrompt>(GetProcAddress(hMod, "?ExitPrompt@@YAX_K0@Z"));
        pEmptyChecklist = reinterpret_cast<FnEmptyChecklist>(GetProcAddress(hMod, "?EmptyChecklist@@YAXXZ"));
        pChecklistString = reinterpret_cast<FnChecklistString>(GetProcAddress(hMod, "?ChecklistString@@YA_K_KH@Z"));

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
        ASSERT_NE(pExitPrompt, nullptr);
        ASSERT_NE(pEmptyChecklist, nullptr);
        ASSERT_NE(pChecklistString, nullptr);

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

TEST_F(SystemCallDllFixture, ExitPromptPreservesBothStringsWithoutFreeingMessage) {
    g_trackedAllocPtrs.clear();
    g_trackedFreedPtrs.clear();
    glob.CreateDeleteString = reinterpret_cast<PTR_FuncCreateStr>(TrackingCreateDeleteString);
    pPassCoreData(&glob);

    pExitPrompt(reinterpret_cast<DWORD_PTR>("hello exit message"),
                reinterpret_cast<DWORD_PTR>("exit caption"));

    ASSERT_NE(glob.pExitPromptString, nullptr);
    ASSERT_NE(glob.pExitPromptString2, nullptr);
    EXPECT_NE(glob.pExitPromptString, glob.pExitPromptString2);

    const DWORD_PTR firstMsg = reinterpret_cast<DWORD_PTR>(glob.pExitPromptString);
    const DWORD_PTR firstCap = reinterpret_cast<DWORD_PTR>(glob.pExitPromptString2);
    const bool msgWasFreed =
        std::find(g_trackedFreedPtrs.begin(), g_trackedFreedPtrs.end(), firstMsg) !=
        g_trackedFreedPtrs.end();
    ASSERT_FALSE(msgWasFreed) << "ExitPrompt freed pExitPromptString when allocating pExitPromptString2";
    EXPECT_STREQ(glob.pExitPromptString, "hello exit message");
    EXPECT_STREQ(glob.pExitPromptString2, "exit caption");

    // Repeated call must free both previous strings even under real CreateSingleString semantics.
    pExitPrompt(reinterpret_cast<DWORD_PTR>("second message"),
                reinterpret_cast<DWORD_PTR>("second caption"));
    ASSERT_NE(glob.pExitPromptString, nullptr);
    ASSERT_NE(glob.pExitPromptString2, nullptr);
    const DWORD_PTR secondMsg = reinterpret_cast<DWORD_PTR>(glob.pExitPromptString);
    const DWORD_PTR secondCap = reinterpret_cast<DWORD_PTR>(glob.pExitPromptString2);
    EXPECT_NE(std::find(g_trackedFreedPtrs.begin(), g_trackedFreedPtrs.end(), firstMsg),
              g_trackedFreedPtrs.end());
    EXPECT_NE(std::find(g_trackedFreedPtrs.begin(), g_trackedFreedPtrs.end(), firstCap),
              g_trackedFreedPtrs.end());
    EXPECT_STREQ(glob.pExitPromptString, "second message");
    EXPECT_STREQ(glob.pExitPromptString2, "second caption");

    // Self-aliasing inputs must copy before freeing the old buffers.
    pExitPrompt(secondMsg, secondCap);
    ASSERT_NE(glob.pExitPromptString, nullptr);
    ASSERT_NE(glob.pExitPromptString2, nullptr);
    EXPECT_NE(std::find(g_trackedFreedPtrs.begin(), g_trackedFreedPtrs.end(), secondMsg),
              g_trackedFreedPtrs.end());
    EXPECT_NE(std::find(g_trackedFreedPtrs.begin(), g_trackedFreedPtrs.end(), secondCap),
              g_trackedFreedPtrs.end());
    EXPECT_STREQ(glob.pExitPromptString, "second message");
    EXPECT_STREQ(glob.pExitPromptString2, "second caption");

    TrackingCreateDeleteString(reinterpret_cast<DWORD_PTR*>(&glob.pExitPromptString), 0);
    TrackingCreateDeleteString(reinterpret_cast<DWORD_PTR*>(&glob.pExitPromptString2), 0);
    EXPECT_EQ(g_trackedAllocPtrs.size(), g_trackedFreedPtrs.size());
}

TEST_F(SystemCallDllFixture, DxDiagGetStringValueHandlesVariantEdgeCases) {
    using FnGetStringValue = HRESULT (*)(void*, IDxDiagContainer*, const WCHAR*, char*, int);
    auto pGetStringValue = reinterpret_cast<FnGetStringValue>(GetProcAddress(
        hMod, "?GetStringValue@CDxDiagInfo@@QEAAJPEAUIDxDiagContainer@@PEB_WPEADH@Z"));
    ASSERT_NE(pGetStringValue, nullptr);

    alignas(16) char dummyThis[64] = {};

    // Non-VT_BSTR must still call VariantClear to avoid leaking COM references.
    RefCountTracker tracker;
    {
        MockDxDiagContainer container;
        container.value.vt = VT_UNKNOWN;
        container.value.punkVal = &tracker;
        tracker.AddRef();
        ASSERT_EQ(tracker.refs, 2u);
        char buf[16] = "untouched";
        EXPECT_EQ(pGetStringValue(dummyThis, &container, L"k", buf, sizeof(buf)), E_INVALIDARG);
        EXPECT_EQ(tracker.refs, 2u);  // container still holds its own ref; GetProp copy was cleared
    }
    EXPECT_EQ(tracker.refs, 1u);

    // VT_BSTR with nullptr bstrVal returns S_OK with empty string.
    {
        MockDxDiagContainer container;
        container.value.vt = VT_BSTR;
        container.value.bstrVal = nullptr;
        char buf[8] = "XXXXXX";
        EXPECT_EQ(pGetStringValue(dummyThis, &container, L"k", buf, sizeof(buf)), S_OK);
        EXPECT_EQ(buf[0], '\0');
    }

    // Invalid buffer length returns E_INVALIDARG.
    {
        MockDxDiagContainer container;
        container.value.vt = VT_BSTR;
        container.value.bstrVal = SysAllocString(L"hello");
        char buf[8] = "XXXXXX";
        EXPECT_EQ(pGetStringValue(dummyThis, &container, L"k", buf, 0), E_INVALIDARG);
        EXPECT_EQ(pGetStringValue(dummyThis, &container, L"k", nullptr, 8), E_INVALIDARG);
        EXPECT_EQ(pGetStringValue(dummyThis, &container, L"k", buf, 4), S_OK);
        EXPECT_STREQ(buf, "hel");
    }

    // Unconvertible wide char clears output and zeroes remaining bytes on non-UTF8 ACP.
    {
        MockDxDiagContainer container;
        container.value.vt = VT_BSTR;
        container.value.bstrVal = SysAllocString(L"A\x2603" L"B");
        char buf[8];
        std::memset(buf, 0xCC, sizeof(buf));
        EXPECT_EQ(pGetStringValue(dummyThis, &container, L"k", buf, sizeof(buf)), S_OK);
        EXPECT_EQ(buf[sizeof(buf) - 1], '\0');
        if (GetACP() != CP_UTF8) {
            EXPECT_EQ(buf[0], '\0');
            for (size_t i = 0; i < sizeof(buf); ++i) {
                EXPECT_EQ(buf[i], '\0');
            }
        }
    }
}

TEST_F(SystemCallDllFixture, EmptyChecklistSkipsNullAndZeroSizedEntriesAndClearsValid) {
    char sentinel[8] = "KEEP";
    char valid[16] = "clearme";
    GlobChecklistStruct entries[3] = {};
    entries[0].dwStringSize = 0;
    entries[0].string = nullptr;
    entries[0].valuea = 1;
    entries[0].valueb = 2;
    entries[0].valuec = 3;
    entries[0].valued = 4;
    entries[1].dwStringSize = 0;
    entries[1].string = sentinel;
    entries[1].valuea = 5;
    entries[2].dwStringSize = sizeof(valid);
    entries[2].string = valid;
    entries[2].valuea = 9;

    glob.checklist = entries;
    glob.dwChecklistArraySize = 3;
    pPassCoreData(&glob);

    const bool noFault = CallVoidNoFault(pEmptyChecklist);
    glob.checklist = nullptr;
    glob.dwChecklistArraySize = 0;

    ASSERT_TRUE(noFault) << "EmptyChecklist faulted on null checklist string entry";
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(entries[i].valuea, -1);
        EXPECT_EQ(entries[i].valueb, -1);
        EXPECT_EQ(entries[i].valuec, -1);
        EXPECT_EQ(entries[i].valued, -1);
    }
    EXPECT_STREQ(sentinel, "KEEP");
    EXPECT_STREQ(valid, "");
}

TEST_F(SystemCallDllFixture, ChecklistStringHandlesAllocFailureAndCopiesValid) {
    char item[16] = "abc";
    GlobChecklistStruct entries[1] = {};
    entries[0].dwStringSize = sizeof(item);
    entries[0].string = item;

    glob.checklist = entries;
    glob.dwChecklistArraySize = 1;
    glob.checklistexists = true;
    glob.checklisthasstrings = true;
    glob.checklistqty = 1;

    glob.CreateDeleteString = reinterpret_cast<PTR_FuncCreateStr>(FailCreateDeleteString);
    pPassCoreData(&glob);

    DWORD_PTR outPtr = 123;
    const bool noFault = CallChecklistStringNoFault(pChecklistString, 0, 1, &outPtr);
    EXPECT_TRUE(noFault) << "ChecklistString faulted when allocation returned null";
    EXPECT_EQ(outPtr, 0u);

    glob.CreateDeleteString = reinterpret_cast<PTR_FuncCreateStr>(TestCreateDeleteString);
    pPassCoreData(&glob);

    DWORD_PTR okPtr = pChecklistString(0, 1);
    glob.checklist = nullptr;
    glob.dwChecklistArraySize = 0;
    ASSERT_NE(okPtr, 0u);
    EXPECT_STREQ(reinterpret_cast<const char*>(okPtr), "abc");
    TestCreateDeleteString(&okPtr, 0);
}

TEST(FilePluginSafeStringTest, DbExecuteFileIndiRejectsOversizedRelativePathWithoutAbort) {
    const fs::path dllPath = ResolveSiblingPluginPath(nullptr, "DBProFileDebug.dll");
    ASSERT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();
    HMODULE hFileMod = LoadLibraryA(dllPath.string().c_str());
    ASSERT_NE(hFileMod, nullptr);

    using FnSetErrorHandler = void (*)(LPVOID);
    using FnPassCoreData = void (*)(LPVOID);
    using FnDbExecuteFileIndi = BOOL (*)(DWORD*, char*, char*, char*, char*, int);
    using FnExecuteFileIndi3 = DWORD (*)(DWORD_PTR, DWORD_PTR, DWORD_PTR);

    auto pSetErrorHandler = reinterpret_cast<FnSetErrorHandler>(
        GetProcAddress(hFileMod, "?SetErrorHandler@@YAXPEAX@Z"));
    auto pPassCoreData = reinterpret_cast<FnPassCoreData>(
        GetProcAddress(hFileMod, "?PassCoreData@@YAXPEAX@Z"));
    auto pDbExecuteFileIndi = reinterpret_cast<FnDbExecuteFileIndi>(
        GetProcAddress(hFileMod, "?DB_ExecuteFileIndi@@YAHPEAKPEAD111H@Z"));
    auto pExecuteFileIndi3 = reinterpret_cast<FnExecuteFileIndi3>(
        GetProcAddress(hFileMod, "?ExecuteFileIndi@@YAK_K00@Z"));

    ASSERT_NE(pSetErrorHandler, nullptr);
    ASSERT_NE(pPassCoreData, nullptr);
    ASSERT_NE(pDbExecuteFileIndi, nullptr);
    ASSERT_NE(pExecuteFileIndi3, nullptr);

    CRuntimeErrorHandler errHandler{0};
    GlobStruct fileGlob{};
    fileGlob.CreateDeleteString = reinterpret_cast<PTR_FuncCreateStr>(TestCreateDeleteString);
    fileGlob.UpdateFilenameFromVirtualTable = NoopUpdateFilename;
    fileGlob.Decrypt = NoopDecrypt;
    fileGlob.Encrypt = NoopEncrypt;

    pSetErrorHandler(&errHandler);
    pPassCoreData(&fileGlob);

    std::string longRelPath(259, 'a');
    char op[] = "";
    char exe[] = "cmd.exe";
    char args[] = "";
    DWORD proc = 0;

    EXPECT_FALSE(pDbExecuteFileIndi(&proc, op, exe, args, longRelPath.data(), 0));
    EXPECT_EQ(proc, 0u);

    errHandler.dwErrorCode = 0;
    EXPECT_EQ(pExecuteFileIndi3(reinterpret_cast<DWORD_PTR>(exe),
                                reinterpret_cast<DWORD_PTR>(args),
                                reinterpret_cast<DWORD_PTR>(longRelPath.c_str())),
              0u);

    pSetErrorHandler(nullptr);
    pPassCoreData(nullptr);
    FreeLibrary(hFileMod);
}

TEST(FilePluginSafeStringTest, DirDriveListAndChecklistForFilesWorkSafely) {
    const fs::path dllPath = ResolveSiblingPluginPath(nullptr, "DBProFileDebug.dll");
    ASSERT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();
    HMODULE hFileMod = LoadLibraryA(dllPath.string().c_str());
    ASSERT_NE(hFileMod, nullptr);

    using FnPassCoreData = void (*)(LPVOID);
    using FnDir = void (*)();
    using FnDriveList = void (*)();
    using FnChecklistForFiles = void (*)();
    using FnFindFirst = void (*)();
    using FnFindNext = void (*)();
    using FnGetFileName = DWORD_PTR (*)(DWORD_PTR);
    using FnGetFileDate = DWORD_PTR (*)(DWORD_PTR);
    using FnGetFileCreation = DWORD_PTR (*)(DWORD_PTR);
    using FnGetFileType = int (*)();

    auto pPassCoreData = reinterpret_cast<FnPassCoreData>(
        GetProcAddress(hFileMod, "?PassCoreData@@YAXPEAX@Z"));
    auto pDir = reinterpret_cast<FnDir>(GetProcAddress(hFileMod, "?Dir@@YAXXZ"));
    auto pDriveList = reinterpret_cast<FnDriveList>(GetProcAddress(hFileMod, "?DriveList@@YAXXZ"));
    auto pChecklistForFiles = reinterpret_cast<FnChecklistForFiles>(
        GetProcAddress(hFileMod, "?ChecklistForFiles@@YAXXZ"));
    auto pFindFirst = reinterpret_cast<FnFindFirst>(GetProcAddress(hFileMod, "?FindFirst@@YAXXZ"));
    auto pFindNext = reinterpret_cast<FnFindNext>(GetProcAddress(hFileMod, "?FindNext@@YAXXZ"));
    auto pGetFileName = reinterpret_cast<FnGetFileName>(GetProcAddress(hFileMod, "?GetFileName@@YA_K_K@Z"));
    auto pGetFileDate = reinterpret_cast<FnGetFileDate>(GetProcAddress(hFileMod, "?GetFileDate@@YA_K_K@Z"));
    auto pGetFileCreation = reinterpret_cast<FnGetFileCreation>(GetProcAddress(hFileMod, "?GetFileCreation@@YA_K_K@Z"));
    auto pGetFileType = reinterpret_cast<FnGetFileType>(GetProcAddress(hFileMod, "?GetFileType@@YAHXZ"));

    ASSERT_NE(pPassCoreData, nullptr);
    ASSERT_NE(pDir, nullptr);
    ASSERT_NE(pDriveList, nullptr);
    ASSERT_NE(pChecklistForFiles, nullptr);
    ASSERT_NE(pFindFirst, nullptr);
    ASSERT_NE(pFindNext, nullptr);
    ASSERT_NE(pGetFileName, nullptr);
    ASSERT_NE(pGetFileDate, nullptr);
    ASSERT_NE(pGetFileCreation, nullptr);
    ASSERT_NE(pGetFileType, nullptr);

    struct ScopedTempCwd {
        std::string origCwd;
        fs::path tempDir;
        ScopedTempCwd() {
            char buf[MAX_PATH] = {};
            GetCurrentDirectoryA(MAX_PATH, buf);
            origCwd = buf;
            tempDir = fs::temp_directory_path() / MakeUniqueTempName("dbp_crt_hardening_file");
            std::error_code ec;
            fs::remove_all(tempDir, ec);
            fs::create_directories(tempDir / "sub_dir", ec);
            std::ofstream(tempDir / "alpha.txt", std::ios::binary) << "hi";
            SetCurrentDirectoryA(tempDir.string().c_str());
        }
        ~ScopedTempCwd() {
            SetCurrentDirectoryA(origCwd.c_str());
            std::error_code ec;
            fs::remove_all(tempDir, ec);
        }
    } guard;

    GlobStruct fileGlob{};
    struct ScopedChecklistCleanup {
        GlobStruct& g;
        ~ScopedChecklistCleanup() {
            if (g.checklist) {
                for (DWORD i = 0; i < g.dwChecklistArraySize; ++i) {
                    TestCreateDeleteString(reinterpret_cast<DWORD_PTR*>(&g.checklist[i].string), 0);
                }
                TestCreateDeleteString(reinterpret_cast<DWORD_PTR*>(&g.checklist), 0);
            }
        }
    } checklistGuard{fileGlob};

    fileGlob.CreateDeleteString = reinterpret_cast<PTR_FuncCreateStr>(TestCreateDeleteString);
    fileGlob.PrintStringFunction = CapturePrintString;
    fileGlob.UpdateFilenameFromVirtualTable = NoopUpdateFilename;
    fileGlob.Decrypt = NoopDecrypt;
    fileGlob.Encrypt = NoopEncrypt;
    pPassCoreData(&fileGlob);

    g_capturedPrints.clear();
    pDir();
    ASSERT_FALSE(g_capturedPrints.empty());
    EXPECT_FALSE(g_capturedPrints[0].empty());
    EXPECT_EQ(g_capturedPrints[0].back(), ':');
    EXPECT_NE(std::find(g_capturedPrints.begin(), g_capturedPrints.end(), "<dir>sub_dir"),
              g_capturedPrints.end());
    EXPECT_NE(std::find(g_capturedPrints.begin(), g_capturedPrints.end(), "alpha.txt"),
              g_capturedPrints.end());

    g_capturedPrints.clear();
    pDriveList();
    EXPECT_NE(std::find(g_capturedPrints.begin(), g_capturedPrints.end(), "C:"),
              g_capturedPrints.end());

    // DriveList must preserve the caller's exact Win32 CWD without needing a manual restore.
    char cwdAfterDriveList[MAX_PATH] = {};
    ASSERT_GT(GetCurrentDirectoryA(MAX_PATH, cwdAfterDriveList), 0u);
    EXPECT_EQ(_stricmp(cwdAfterDriveList, guard.tempDir.string().c_str()), 0)
        << "DriveList corrupted CWD: got " << cwdAfterDriveList
        << " expected " << guard.tempDir.string();

    pChecklistForFiles();
    EXPECT_TRUE(fileGlob.checklistexists);
    bool foundAlpha = false;
    bool foundSubDir = false;
    std::string seenEntries;
    for (int i = 0; i < fileGlob.checklistqty && fileGlob.checklist; ++i) {
        ASSERT_NE(fileGlob.checklist[i].string, nullptr);
        EXPECT_GT(fileGlob.checklist[i].dwStringSize, 0u);
        seenEntries += fileGlob.checklist[i].string;
        seenEntries += '|';
        if (std::strcmp(fileGlob.checklist[i].string, "alpha.txt") == 0) {
            foundAlpha = true;
            EXPECT_EQ(fileGlob.checklist[i].valuea, 0);
        } else if (std::strcmp(fileGlob.checklist[i].string, "sub_dir") == 0) {
            foundSubDir = true;
            EXPECT_EQ(fileGlob.checklist[i].valuea, 1);
        }
    }
    EXPECT_TRUE(foundAlpha) << "seen=" << seenEntries;
    EXPECT_TRUE(foundSubDir) << "seen=" << seenEntries;

    bool sawMetadata = false;
    pFindFirst();
    for (int i = 0; i < 16 && pGetFileType() != -1; ++i) {
        DWORD_PTR namePtr = pGetFileName(0);
        if (namePtr) {
            const bool isAlpha = (std::strcmp(reinterpret_cast<const char*>(namePtr), "alpha.txt") == 0);
            TestCreateDeleteString(&namePtr, 0);
            if (isAlpha) {
                DWORD_PTR datePtr = pGetFileDate(0);
                DWORD_PTR createPtr = pGetFileCreation(0);
                ASSERT_NE(datePtr, 0u);
                ASSERT_NE(createPtr, 0u);
                EXPECT_GT(std::strlen(reinterpret_cast<const char*>(datePtr)), 0u);
                EXPECT_GT(std::strlen(reinterpret_cast<const char*>(createPtr)), 0u);
                TestCreateDeleteString(&datePtr, 0);
                TestCreateDeleteString(&createPtr, 0);
                sawMetadata = true;
                break;
            }
        }
        pFindNext();
    }
    EXPECT_TRUE(sawMetadata);

    pPassCoreData(nullptr);
    FreeLibrary(hFileMod);
}

TEST(FilePluginSafeStringTest, MakePathToThisFolderHandlesLongSegmentAndRestoresCwd) {
    const fs::path dllPath = ResolveSiblingPluginPath(nullptr, "DBProFileDebug.dll");
    ASSERT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();
    HMODULE hFileMod = LoadLibraryA(dllPath.string().c_str());
    ASSERT_NE(hFileMod, nullptr);

    using FnMakePath = void (*)(char*);
    auto pMakePath = reinterpret_cast<FnMakePath>(
        GetProcAddress(hFileMod, "?MakePathToThisFolder@@YAXPEAD@Z"));
    ASSERT_NE(pMakePath, nullptr);

    struct ScopedTempCwd {
        std::string origCwd;
        fs::path tempDir;
        ScopedTempCwd() {
            char buf[MAX_PATH] = {};
            GetCurrentDirectoryA(MAX_PATH, buf);
            origCwd = buf;
            tempDir = fs::temp_directory_path() / MakeUniqueTempName("dbp_mkpath");
            std::error_code ec;
            fs::remove_all(tempDir, ec);
            fs::create_directories(tempDir, ec);
            SetCurrentDirectoryA(tempDir.string().c_str());
        }
        ~ScopedTempCwd() {
            SetCurrentDirectoryA(origCwd.c_str());
            std::error_code ec;
            fs::remove_all(tempDir, ec);
        }
    } guard;

    std::string longSeg = std::string(256, 'x') + "\\a";
    pMakePath(longSeg.data());
    char cwdNow[MAX_PATH] = {};
    ASSERT_GT(GetCurrentDirectoryA(MAX_PATH, cwdNow), 0u);
    EXPECT_EQ(_stricmp(cwdNow, guard.tempDir.string().c_str()), 0);

    char nested[] = "nested_a\\nested_b\\leaf.dat";
    pMakePath(nested);
    EXPECT_TRUE(fs::is_directory(guard.tempDir / "nested_a" / "nested_b"));
    ASSERT_GT(GetCurrentDirectoryA(MAX_PATH, cwdNow), 0u);
    EXPECT_EQ(_stricmp(cwdNow, guard.tempDir.string().c_str()), 0);

    FreeLibrary(hFileMod);
}

TEST(SystemAndFileSafeStringSourceTest, NoUnsafeOrWatsonCrtCallsInBuiltSources) {
    static const char* const kFiles[] = {
        "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/System/CSystemC.cpp",
        "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/System/dxdiaginfo.cpp",
        "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/File/CFileC.cpp",
    };
    static const std::pair<const char*, const char*> kForbidden[] = {
        {R"(\bstrcpy\s*\()", "strcpy("},
        {R"(\bstrcat\s*\()", "strcat("},
        {R"(\bsprintf\s*\()", "sprintf("},
        {R"(\bvsprintf\s*\()", "vsprintf("},
        {R"(\bwsprintf\s*\()", "wsprintf("},
        {R"(\bwsprintfA\s*\()", "wsprintfA("},
        {R"(\bwsprintfW\s*\()", "wsprintfW("},
        {R"(\bstrcpy_s\s*\()", "strcpy_s("},
        {R"(\bstrcat_s\s*\()", "strcat_s("},
        {R"(\bsprintf_s\s*\()", "sprintf_s("},
    };
    for (const char* relPath : kFiles) {
        const std::string src = ReadRepoSourceFile(relPath);
        ASSERT_FALSE(src.empty()) << "Failed to read " << relPath;
        const std::string code = StripCommentsAndLiterals(src);
        for (const auto& [pattern, label] : kForbidden) {
            const std::regex re(pattern);
            const auto begin = std::sregex_iterator(code.begin(), code.end(), re);
            const auto count = std::distance(begin, std::sregex_iterator());
            EXPECT_EQ(count, 0) << "Found " << count << " call(s) to " << label
                                << " in " << relPath;
        }
    }
}

}  // namespace
