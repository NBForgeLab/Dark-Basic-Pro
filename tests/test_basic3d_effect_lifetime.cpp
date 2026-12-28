// test_basic3d_effect_lifetime.cpp
// Regression tests for DBProBasic3DDebug.dll m_EffectList bounds and
// DeleteEffect(65535) OOB crash (CommonC.h:81/177, CommonC.cpp:59/977/994,
// CObjectsC.cpp:4271/5181).
//
// In the unfixed DLL, MAX_EFFECTS=65535 allocates m_EffectList[65535]
// (valid indices 0..65534), while ConfirmEffect/ConfirmNewEffect/GetEffectExist
// accept 1..65535. Index 65535 lands directly on g_pUniverse (RVA +0x80000 - 8),
// so FPSC-GameMain.dba:328 (`for e=1 to 65535 : if effect exist(e)=1 : delete
// effect e`) reads g_pUniverse as an sEffectItem* and crashes in DeleteEffect.
//
// Env override (optional):
//   DBP_BASIC3D_DLL_PATH - path to DBProBasic3DDebug.dll

#include <gtest/gtest.h>
#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "DBOData.h"
#include "globstruct.h"

namespace fs = std::filesystem;

namespace {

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

GlobStruct& GetTestGlob() {
    static GlobStruct glob = [] {
        GlobStruct g{};
        g.CreateDeleteString = reinterpret_cast<PTR_FuncCreateStr>(TestCreateDeleteString);
        g.UpdateFilenameFromVirtualTable = NoopUpdateFilename;
        g.Decrypt = NoopDecrypt;
        g.Encrypt = NoopEncrypt;
        return g;
    }();
    return glob;
}

fs::path ResolveBasic3DDllPath() {
    if (const char* overridePath = std::getenv("DBP_BASIC3D_DLL_PATH"); overridePath && *overridePath) {
        return fs::path(overridePath);
    }
    const fs::path exeDir = [] {
        char buf[MAX_PATH] = {};
        DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
        return fs::path(std::string(buf, n)).parent_path();
    }();
    const fs::path candidates[] = {
        exeDir / "plugins" / "DBProBasic3DDebug.dll",
        exeDir / "DBProBasic3DDebug.dll",
        fs::path(DBP_TEST_SOURCE_ROOT) / "out/build/windows-x64-release/bin/Release/plugins/DBProBasic3DDebug.dll",
        fs::path(DBP_TEST_SOURCE_ROOT) / "Install/Compiler/plugins/DBProBasic3DDebug.dll",
    };
    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(c, ec)) return c;
    }
    return candidates[2];
}

struct Basic3DSymbols {
    HMODULE module = nullptr;
    void (*passCore)(LPVOID) = nullptr;
    int (*getEffectExist)(int) = nullptr;
    void (*deleteEffect)(int) = nullptr;
    GlobStruct** globSlot = nullptr;
    void** effectList = nullptr;
    void** universePtr = nullptr;
    int* areaBox = nullptr;
    int* areaBoxCount = nullptr;
    void** memblockExistFn = nullptr;

    ~Basic3DSymbols() {
        if (module) FreeLibrary(module);
    }
};

bool LoadBasic3DSymbols(Basic3DSymbols& out) {
    const fs::path dllPath = ResolveBasic3DDllPath();
    EXPECT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();
    if (!fs::exists(dllPath)) return false;

    out.module = LoadLibraryA(dllPath.string().c_str());
    EXPECT_NE(out.module, nullptr) << "LoadLibrary failed for " << dllPath.string();
    if (!out.module) return false;

    out.passCore = reinterpret_cast<void (*)(LPVOID)>(
        GetProcAddress(out.module, "?PassCoreData@@YAXPEAX@Z"));
    out.getEffectExist = reinterpret_cast<int (*)(int)>(
        GetProcAddress(out.module, "?GetEffectExist@@YAHH@Z"));
    out.deleteEffect = reinterpret_cast<void (*)(int)>(
        GetProcAddress(out.module, "?DeleteEffect@@YAXH@Z"));
    out.globSlot = reinterpret_cast<GlobStruct**>(
        GetProcAddress(out.module, "?g_pGlob@@3PEAUGlobStruct@@EA"));
    out.effectList = reinterpret_cast<void**>(
        GetProcAddress(out.module, "?m_EffectList@@3PAPEAUsEffectItem@@A"));
    out.universePtr = reinterpret_cast<void**>(
        GetProcAddress(out.module, "?g_pUniverse@@3PEAVcUniverse@@EA"));
    out.areaBox = reinterpret_cast<int*>(
        GetProcAddress(out.module, "?g_iAreaBox@@3HA"));
    out.areaBoxCount = reinterpret_cast<int*>(
        GetProcAddress(out.module, "?g_iAreaBoxCount@@3HA"));
    out.memblockExistFn = reinterpret_cast<void**>(
        GetProcAddress(out.module, "?g_Memblock_GetMemblockExist@@3P6AHH@ZEA"));

    EXPECT_NE(out.passCore, nullptr);
    EXPECT_NE(out.getEffectExist, nullptr);
    EXPECT_NE(out.deleteEffect, nullptr);
    EXPECT_NE(out.globSlot, nullptr);
    EXPECT_NE(out.effectList, nullptr);
    EXPECT_NE(out.universePtr, nullptr);
    EXPECT_NE(out.areaBox, nullptr);
    EXPECT_NE(out.areaBoxCount, nullptr);
    EXPECT_NE(out.memblockExistFn, nullptr);

    if (!out.passCore || !out.getEffectExist || !out.deleteEffect ||
        !out.globSlot || !out.effectList || !out.universePtr ||
        !out.areaBox || !out.areaBoxCount || !out.memblockExistFn) {
        return false;
    }

    // Bind g_pGlob without invoking PassCoreData (which requires a live D3D9 device).
    *out.globSlot = &GetTestGlob();
    return true;
}

bool RangesOverlap(uintptr_t aStart, size_t aSize, uintptr_t bStart, size_t bSize) {
    return aStart < bStart + bSize && bStart < aStart + aSize;
}

DWORD CallDeleteEffectWithSeh(void (*fn)(int), int effectId) {
    __try {
        fn(effectId);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

}  // namespace

TEST(Basic3DEffectLifetimeTest, EffectListSlot65535DoesNotOverlapAdjacentGlobals) {
    Basic3DSymbols b3d;
    ASSERT_TRUE(LoadBasic3DSymbols(b3d));

    // 1-based effect IDs 1..65535 require 65536 pointer slots (0..65535).
    const uintptr_t listStart = reinterpret_cast<uintptr_t>(b3d.effectList);
    constexpr size_t kListBytes = (65535u + 1u) * sizeof(void*);

    EXPECT_FALSE(RangesOverlap(listStart, kListBytes, reinterpret_cast<uintptr_t>(b3d.universePtr), sizeof(void*)))
        << "m_EffectList[0..65535] overlaps g_pUniverse (list="
        << std::hex << listStart << ", listEnd=" << (listStart + kListBytes)
        << ", g_pUniverse=" << reinterpret_cast<uintptr_t>(b3d.universePtr) << ")";
    EXPECT_FALSE(RangesOverlap(listStart, kListBytes, reinterpret_cast<uintptr_t>(b3d.areaBox), sizeof(int)))
        << "m_EffectList[0..65535] overlaps g_iAreaBox";
    EXPECT_FALSE(RangesOverlap(listStart, kListBytes, reinterpret_cast<uintptr_t>(b3d.areaBoxCount), sizeof(int)))
        << "m_EffectList[0..65535] overlaps g_iAreaBoxCount";
    EXPECT_FALSE(RangesOverlap(listStart, kListBytes, reinterpret_cast<uintptr_t>(b3d.memblockExistFn), sizeof(void*)))
        << "m_EffectList[0..65535] overlaps g_Memblock_GetMemblockExist";
}

TEST(Basic3DEffectLifetimeTest, GetEffectExistAndDeleteEffect65535PreserveUniverse) {
    Basic3DSymbols b3d;
    ASSERT_TRUE(LoadBasic3DSymbols(b3d));

    // Mirror FPSC-Game.exe after universe creation: g_pUniverse points at an
    // object whose first qword holds debug-heap bytes (0xBAADF00D00000000).
    // FPSC-GameMain.dba:328 runs:
    //   for e=1 to 65535 : if effect exist(e)=1 : delete effect e : endif : next e
    void* savedUniverse = *b3d.universePtr;
    void* fakeVtblOrHeap = reinterpret_cast<void*>(static_cast<uintptr_t>(0xBAADF00D00000000ULL));
    void* fakeUniverseFirstField = &fakeVtblOrHeap;
    *b3d.universePtr = &fakeUniverseFirstField;

    const int exists65535 = b3d.getEffectExist(65535);
    const DWORD deleteExc = (exists65535 == 1)
        ? CallDeleteEffectWithSeh(b3d.deleteEffect, 65535)
        : 0u;
    void* universeAfter = *b3d.universePtr;

    // Restore before assertions so no state leaks.
    *b3d.universePtr = savedUniverse;

    EXPECT_EQ(exists65535, 0)
        << "GetEffectExist(65535) falsely saw non-null g_pUniverse";
    EXPECT_EQ(deleteExc, 0u)
        << "DeleteEffect(65535) raised exception 0x" << std::hex << deleteExc;
    EXPECT_EQ(universeAfter, static_cast<void*>(&fakeUniverseFirstField))
        << "DeleteEffect(65535) clobbered g_pUniverse";
}

TEST(Basic3DEffectLifetimeTest, Slot65535IsUsableAndOutOfRangeIdsAreRejected) {
    Basic3DSymbols b3d;
    ASSERT_TRUE(LoadBasic3DSymbols(b3d));

    EXPECT_EQ(b3d.getEffectExist(-1), 0);
    EXPECT_EQ(b3d.getEffectExist(0), 0);
    EXPECT_EQ(b3d.getEffectExist(65534), 0);
    EXPECT_EQ(b3d.getEffectExist(65535), 0);
    EXPECT_EQ(b3d.getEffectExist(65536), 0);

    EXPECT_EQ(CallDeleteEffectWithSeh(b3d.deleteEffect, -1), 0u);
    EXPECT_EQ(CallDeleteEffectWithSeh(b3d.deleteEffect, 0), 0u);
    EXPECT_EQ(CallDeleteEffectWithSeh(b3d.deleteEffect, 65535), 0u);
    EXPECT_EQ(CallDeleteEffectWithSeh(b3d.deleteEffect, 65536), 0u);

    // Ensure writing slot 65535 does not touch g_pUniverse and is reported by GetEffectExist(65535).
    void* savedUniverse = *b3d.universePtr;
    void* savedSlot65535 = b3d.effectList[65535];
    int dummyMarker = 0;

    *b3d.universePtr = nullptr;
    b3d.effectList[65535] = &dummyMarker;

    const int existsWhenSet = b3d.getEffectExist(65535);
    void* universeAfterWrite = *b3d.universePtr;

    b3d.effectList[65535] = savedSlot65535;
    *b3d.universePtr = savedUniverse;

    EXPECT_EQ(existsWhenSet, 1);
    EXPECT_EQ(universeAfterWrite, nullptr)
        << "Writing m_EffectList[65535] mutated g_pUniverse";
}

namespace {

constexpr int kMaxVertexShaders = 30;
constexpr uint32_t kErrB3DVShaderNumberIllegal = 7701;
constexpr uint32_t kErrB3DVShaderStreamPosInvalid = 7704;

struct DiagnosticContextPrefix {
    uint32_t errorCode;
};

struct VertexShaderMirror {
    void* pVertexShader;
    void* pVertexDec;
    DWORD dwDecArrayCount;
    void* pDecArray;
};
static_assert(sizeof(VertexShaderMirror) == 32);

struct PixelShaderMirror {
    void* pPixelShader;
};
static_assert(sizeof(PixelShaderMirror) == 8);

struct FullPickResultMirror {
    int iObjectID;
    float fPickDistance;
    float vecPickX;
    float vecPickY;
    float vecPickZ;
};
static_assert(sizeof(FullPickResultMirror) == 20);

struct Basic3DShaderSymbols {
    HMODULE module = nullptr;
    int (*vertexShaderExist)(int) = nullptr;
    int (*pixelShaderExist)(int) = nullptr;
    void (*deleteVertexShader)(int) = nullptr;
    void (*deletePixelShader)(int) = nullptr;
    void (*createVertexShaderFromFile)(int, DWORD_PTR) = nullptr;
    void (*createPixelShaderFromFile)(int, DWORD_PTR) = nullptr;
    void (*setVertexShaderStreamCount)(int, int) = nullptr;
    void (*setVertexShaderStream)(int, int, int, int) = nullptr;
    void (*setVertexShaderVector)(int, DWORD, int, DWORD) = nullptr;
    void (*setVertexShaderMatrix)(int, DWORD, int, DWORD) = nullptr;
    void (*clearLastDiagnosticContext)() = nullptr;
    const DiagnosticContextPrefix* (*getLastDiagnosticContext)() = nullptr;
    GlobStruct** globSlot = nullptr;
    VertexShaderMirror* vertexShaders = nullptr;
    PixelShaderMirror* pixelShaders = nullptr;
    FullPickResultMirror* pickResult = nullptr;
    void* collisionResult = nullptr;
    void** effectList = nullptr;
    int* nodeTreeSubDivCount = nullptr;

    ~Basic3DShaderSymbols() {
        if (module) FreeLibrary(module);
    }

    uint32_t LastError() const {
        const auto* ctx = getLastDiagnosticContext();
        return ctx ? ctx->errorCode : 0u;
    }
};

bool LoadBasic3DShaderSymbols(Basic3DShaderSymbols& out) {
    const fs::path dllPath = ResolveBasic3DDllPath();
    EXPECT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();
    if (!fs::exists(dllPath)) return false;

    out.module = LoadLibraryA(dllPath.string().c_str());
    EXPECT_NE(out.module, nullptr) << "LoadLibrary failed for " << dllPath.string();
    if (!out.module) return false;

    out.vertexShaderExist = reinterpret_cast<int (*)(int)>(
        GetProcAddress(out.module, "?VertexShaderExist@@YAHH@Z"));
    out.pixelShaderExist = reinterpret_cast<int (*)(int)>(
        GetProcAddress(out.module, "?PixelShaderExist@@YAHH@Z"));
    out.deleteVertexShader = reinterpret_cast<void (*)(int)>(
        GetProcAddress(out.module, "?DeleteVertexShader@@YAXH@Z"));
    out.deletePixelShader = reinterpret_cast<void (*)(int)>(
        GetProcAddress(out.module, "?DeletePixelShader@@YAXH@Z"));
    out.createVertexShaderFromFile = reinterpret_cast<void (*)(int, DWORD_PTR)>(
        GetProcAddress(out.module, "?CreateVertexShaderFromFile@@YAXH_K@Z"));
    out.createPixelShaderFromFile = reinterpret_cast<void (*)(int, DWORD_PTR)>(
        GetProcAddress(out.module, "?CreatePixelShaderFromFile@@YAXH_K@Z"));
    out.setVertexShaderStreamCount = reinterpret_cast<void (*)(int, int)>(
        GetProcAddress(out.module, "?SetVertexShaderStreamCount@@YAXHH@Z"));
    out.setVertexShaderStream = reinterpret_cast<void (*)(int, int, int, int)>(
        GetProcAddress(out.module, "?SetVertexShaderStream@@YAXHHHH@Z"));
    out.setVertexShaderVector = reinterpret_cast<void (*)(int, DWORD, int, DWORD)>(
        GetProcAddress(out.module, "?SetVertexShaderVector@@YAXHKHK@Z"));
    out.setVertexShaderMatrix = reinterpret_cast<void (*)(int, DWORD, int, DWORD)>(
        GetProcAddress(out.module, "?SetVertexShaderMatrix@@YAXHKHK@Z"));
    out.clearLastDiagnosticContext = reinterpret_cast<void (*)()>(
        GetProcAddress(out.module, "?ClearLastDiagnosticContext@@YAXXZ"));
    out.getLastDiagnosticContext = reinterpret_cast<const DiagnosticContextPrefix* (*)()>(
        GetProcAddress(out.module, "?GetLastDiagnosticContext@@YAPEBUDBP_DiagnosticContext@@XZ"));
    out.globSlot = reinterpret_cast<GlobStruct**>(
        GetProcAddress(out.module, "?g_pGlob@@3PEAUGlobStruct@@EA"));
    out.vertexShaders = reinterpret_cast<VertexShaderMirror*>(
        GetProcAddress(out.module, "?m_VertexShaders@@3PAUsVertexShader@@A"));
    out.pixelShaders = reinterpret_cast<PixelShaderMirror*>(
        GetProcAddress(out.module, "?m_PixelShaders@@3PAUsPixelShader@@A"));
    out.pickResult = reinterpret_cast<FullPickResultMirror*>(
        GetProcAddress(out.module, "?g_DBPROPickResult@@3UsFullPickResult@@A"));
    out.collisionResult = reinterpret_cast<void*>(
        GetProcAddress(out.module, "?g_DBPROCollisionResult@@3UsFullCollisionResult@@A"));
    out.effectList = reinterpret_cast<void**>(
        GetProcAddress(out.module, "?m_EffectList@@3PAPEAUsEffectItem@@A"));
    out.nodeTreeSubDivCount = reinterpret_cast<int*>(
        GetProcAddress(out.module, "?g_iNodeTreeSubDivisionCount@@3HA"));

    EXPECT_NE(out.vertexShaderExist, nullptr);
    EXPECT_NE(out.pixelShaderExist, nullptr);
    EXPECT_NE(out.deleteVertexShader, nullptr);
    EXPECT_NE(out.deletePixelShader, nullptr);
    EXPECT_NE(out.createVertexShaderFromFile, nullptr);
    EXPECT_NE(out.createPixelShaderFromFile, nullptr);
    EXPECT_NE(out.setVertexShaderStreamCount, nullptr);
    EXPECT_NE(out.setVertexShaderStream, nullptr);
    EXPECT_NE(out.setVertexShaderVector, nullptr);
    EXPECT_NE(out.setVertexShaderMatrix, nullptr);
    EXPECT_NE(out.clearLastDiagnosticContext, nullptr);
    EXPECT_NE(out.getLastDiagnosticContext, nullptr);
    EXPECT_NE(out.globSlot, nullptr);
    EXPECT_NE(out.vertexShaders, nullptr);
    EXPECT_NE(out.pixelShaders, nullptr);
    EXPECT_NE(out.pickResult, nullptr);
    EXPECT_NE(out.collisionResult, nullptr);
    EXPECT_NE(out.effectList, nullptr);
    EXPECT_NE(out.nodeTreeSubDivCount, nullptr);

    if (!out.vertexShaderExist || !out.pixelShaderExist ||
        !out.deleteVertexShader || !out.deletePixelShader ||
        !out.createVertexShaderFromFile || !out.createPixelShaderFromFile ||
        !out.setVertexShaderStreamCount || !out.setVertexShaderStream ||
        !out.setVertexShaderVector || !out.setVertexShaderMatrix ||
        !out.clearLastDiagnosticContext || !out.getLastDiagnosticContext ||
        !out.globSlot || !out.vertexShaders || !out.pixelShaders ||
        !out.pickResult || !out.collisionResult || !out.effectList ||
        !out.nodeTreeSubDivCount) {
        return false;
    }

    *out.globSlot = &GetTestGlob();
    out.clearLastDiagnosticContext();
    return true;
}

DWORD CallIntFnWithSeh(int (*fn)(int), int id, int* outRet) {
    __try {
        *outRet = fn(id);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

DWORD CallCreateShaderWithSeh(void (*fn)(int, DWORD_PTR), int id, DWORD_PTR path) {
    __try {
        fn(id, path);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

DWORD CallStreamCountWithSeh(void (*fn)(int, int), int id, int count) {
    __try {
        fn(id, count);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

DWORD CallStreamWithSeh(void (*fn)(int, int, int, int), int id, int pos, int usage, int type) {
    __try {
        fn(id, pos, usage, type);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

DWORD CallConstWithSeh(void (*fn)(int, DWORD, int, DWORD), int id, DWORD reg, int idx, DWORD count) {
    __try {
        fn(id, reg, idx, count);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

}  // namespace

TEST(Basic3DShaderBoundsTest, ShaderArraysDoNotOverlapAdjacentGlobals) {
    Basic3DShaderSymbols b3d;
    ASSERT_TRUE(LoadBasic3DShaderSymbols(b3d));

    const uintptr_t vsStart = reinterpret_cast<uintptr_t>(b3d.vertexShaders);
    constexpr size_t kVsBytes = kMaxVertexShaders * sizeof(VertexShaderMirror);
    const uintptr_t psStart = reinterpret_cast<uintptr_t>(b3d.pixelShaders);
    constexpr size_t kPsBytes = kMaxVertexShaders * sizeof(PixelShaderMirror);
    const uintptr_t pickAddr = reinterpret_cast<uintptr_t>(b3d.pickResult);
    const uintptr_t subDivAddr = reinterpret_cast<uintptr_t>(b3d.nodeTreeSubDivCount);
    const uintptr_t effectStart = reinterpret_cast<uintptr_t>(b3d.effectList);
    constexpr size_t kEffectBytes = (65535u + 1u) * sizeof(void*);

    EXPECT_FALSE(RangesOverlap(vsStart, kVsBytes, psStart, kPsBytes));
    EXPECT_FALSE(RangesOverlap(vsStart, kVsBytes, pickAddr, sizeof(FullPickResultMirror)));
    EXPECT_FALSE(RangesOverlap(vsStart, kVsBytes, subDivAddr, sizeof(int)));
    EXPECT_FALSE(RangesOverlap(vsStart, kVsBytes, effectStart, kEffectBytes));

    EXPECT_FALSE(RangesOverlap(psStart, kPsBytes, pickAddr, sizeof(FullPickResultMirror)));
    EXPECT_FALSE(RangesOverlap(psStart, kPsBytes, subDivAddr, sizeof(int)));
    EXPECT_FALSE(RangesOverlap(psStart, kPsBytes, effectStart, kEffectBytes));
}

TEST(Basic3DShaderBoundsTest, VertexShaderOutOfRangeIdsRejectedAndPreservePickResult) {
    Basic3DShaderSymbols b3d;
    ASSERT_TRUE(LoadBasic3DShaderSymbols(b3d));

    const FullPickResultMirror savedPick = *b3d.pickResult;
    const FullPickResultMirror sentinelPick{42, 12.5f, 1.0f, 2.0f, 3.0f};
    *b3d.pickResult = sentinelPick;

    int existNeg = -1, existMax = -1, existOver = -1;
    b3d.clearLastDiagnosticContext();
    const DWORD existNegExc = CallIntFnWithSeh(b3d.vertexShaderExist, -1, &existNeg);
    const uint32_t existNegErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD existMaxExc = CallIntFnWithSeh(b3d.vertexShaderExist, kMaxVertexShaders, &existMax);
    const uint32_t existMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD existOverExc = CallIntFnWithSeh(b3d.vertexShaderExist, kMaxVertexShaders + 1, &existOver);
    const uint32_t existOverErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD delNegExc = CallDeleteEffectWithSeh(b3d.deleteVertexShader, -1);
    const uint32_t delNegErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD delMaxExc = CallDeleteEffectWithSeh(b3d.deleteVertexShader, kMaxVertexShaders);
    const uint32_t delMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD delOverExc = CallDeleteEffectWithSeh(b3d.deleteVertexShader, kMaxVertexShaders + 1);
    const uint32_t delOverErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD createMaxExc = CallCreateShaderWithSeh(b3d.createVertexShaderFromFile, kMaxVertexShaders, 0);
    const uint32_t createMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD streamCountMaxExc = CallStreamCountWithSeh(b3d.setVertexShaderStreamCount, kMaxVertexShaders, 1);
    const uint32_t streamCountMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD streamMaxExc = CallStreamWithSeh(b3d.setVertexShaderStream, kMaxVertexShaders, 1, 0, 2);
    const uint32_t streamMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD vecMaxExc = CallConstWithSeh(b3d.setVertexShaderVector, kMaxVertexShaders, 0, 0, 1);
    const uint32_t vecMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD matMaxExc = CallConstWithSeh(b3d.setVertexShaderMatrix, kMaxVertexShaders, 0, 0, 1);
    const uint32_t matMaxErr = b3d.LastError();

    const FullPickResultMirror pickAfter = *b3d.pickResult;
    *b3d.pickResult = savedPick;

    EXPECT_EQ(existNegExc, 0u);
    EXPECT_EQ(existNeg, 0);
    EXPECT_EQ(existNegErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(existMaxExc, 0u);
    EXPECT_EQ(existMax, 0) << "VertexShaderExist(30) read past m_VertexShaders[0..29] into g_DBPROPickResult";
    EXPECT_EQ(existMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(existOverExc, 0u);
    EXPECT_EQ(existOver, 0);
    EXPECT_EQ(existOverErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(delNegExc, 0u);
    EXPECT_EQ(delNegErr, kErrB3DVShaderNumberIllegal);
    EXPECT_EQ(delMaxExc, 0u) << "DeleteVertexShader(30) crashed releasing g_DBPROPickResult";
    EXPECT_EQ(delMaxErr, kErrB3DVShaderNumberIllegal);
    EXPECT_EQ(delOverExc, 0u);
    EXPECT_EQ(delOverErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(createMaxExc, 0u) << "CreateVertexShaderFromFile(30) crashed releasing g_DBPROPickResult";
    EXPECT_EQ(createMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(streamCountMaxExc, 0u);
    EXPECT_EQ(streamCountMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(streamMaxExc, 0u);
    EXPECT_EQ(streamMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(vecMaxExc, 0u);
    EXPECT_EQ(vecMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(matMaxExc, 0u);
    EXPECT_EQ(matMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(pickAfter.iObjectID, sentinelPick.iObjectID);
    EXPECT_EQ(pickAfter.fPickDistance, sentinelPick.fPickDistance);
    EXPECT_EQ(pickAfter.vecPickX, sentinelPick.vecPickX);
    EXPECT_EQ(pickAfter.vecPickY, sentinelPick.vecPickY);
    EXPECT_EQ(pickAfter.vecPickZ, sentinelPick.vecPickZ)
        << "Out-of-range vertex shader call corrupted g_DBPROPickResult";
}

TEST(Basic3DShaderBoundsTest, PixelShaderOutOfRangeIdsRejectedAndPreserveNodeTreeDepth) {
    Basic3DShaderSymbols b3d;
    ASSERT_TRUE(LoadBasic3DShaderSymbols(b3d));

    const int savedSubDiv = *b3d.nodeTreeSubDivCount;
    constexpr int kSentinelSubDiv = 7;
    *b3d.nodeTreeSubDivCount = kSentinelSubDiv;

    int existNeg = -1, existMax = -1, existOver = -1;
    b3d.clearLastDiagnosticContext();
    const DWORD existNegExc = CallIntFnWithSeh(b3d.pixelShaderExist, -1, &existNeg);
    const uint32_t existNegErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD existMaxExc = CallIntFnWithSeh(b3d.pixelShaderExist, kMaxVertexShaders, &existMax);
    const uint32_t existMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD existOverExc = CallIntFnWithSeh(b3d.pixelShaderExist, kMaxVertexShaders + 1, &existOver);
    const uint32_t existOverErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD delNegExc = CallDeleteEffectWithSeh(b3d.deletePixelShader, -1);
    const uint32_t delNegErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD delMaxExc = CallDeleteEffectWithSeh(b3d.deletePixelShader, kMaxVertexShaders);
    const uint32_t delMaxErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD delOverExc = CallDeleteEffectWithSeh(b3d.deletePixelShader, kMaxVertexShaders + 1);
    const uint32_t delOverErr = b3d.LastError();

    b3d.clearLastDiagnosticContext();
    const DWORD createMaxExc = CallCreateShaderWithSeh(b3d.createPixelShaderFromFile, kMaxVertexShaders, 0);
    const uint32_t createMaxErr = b3d.LastError();

    const int subDivAfter = *b3d.nodeTreeSubDivCount;
    *b3d.nodeTreeSubDivCount = savedSubDiv;

    EXPECT_EQ(existNegExc, 0u);
    EXPECT_EQ(existNeg, 0);
    EXPECT_EQ(existNegErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(existMaxExc, 0u);
    EXPECT_EQ(existMax, 0) << "PixelShaderExist(30) read past m_PixelShaders[0..29] into g_iNodeTreeSubDivisionCount";
    EXPECT_EQ(existMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(existOverExc, 0u);
    EXPECT_EQ(existOver, 0);
    EXPECT_EQ(existOverErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(delNegExc, 0u);
    EXPECT_EQ(delNegErr, kErrB3DVShaderNumberIllegal);
    EXPECT_EQ(delMaxExc, 0u) << "DeletePixelShader(30) crashed releasing g_iNodeTreeSubDivisionCount";
    EXPECT_EQ(delMaxErr, kErrB3DVShaderNumberIllegal);
    EXPECT_EQ(delOverExc, 0u);
    EXPECT_EQ(delOverErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(createMaxExc, 0u) << "CreatePixelShaderFromFile(30) crashed releasing g_iNodeTreeSubDivisionCount";
    EXPECT_EQ(createMaxErr, kErrB3DVShaderNumberIllegal);

    EXPECT_EQ(subDivAfter, kSentinelSubDiv)
        << "Out-of-range pixel shader call corrupted g_iNodeTreeSubDivisionCount";
}

TEST(Basic3DShaderBoundsTest, ValidBoundarySlotsAndStreamPosOneBasedGuard) {
    Basic3DShaderSymbols b3d;
    ASSERT_TRUE(LoadBasic3DShaderSymbols(b3d));

    const FullPickResultMirror savedPick = *b3d.pickResult;
    const int savedSubDiv = *b3d.nodeTreeSubDivCount;
    const VertexShaderMirror savedVs0 = b3d.vertexShaders[0];
    const VertexShaderMirror savedVsLast = b3d.vertexShaders[kMaxVertexShaders - 1];
    const PixelShaderMirror savedPs0 = b3d.pixelShaders[0];
    const PixelShaderMirror savedPsLast = b3d.pixelShaders[kMaxVertexShaders - 1];

    *b3d.pickResult = {};
    *b3d.nodeTreeSubDivCount = 0;

    // Slots 0 and MAX_VERTEX_SHADERS - 1 (29) are valid and disjoint from adjacent globals.
    int dummyMarker = 0;
    b3d.vertexShaders[0].pVertexShader = nullptr;
    b3d.vertexShaders[kMaxVertexShaders - 1].pVertexShader = nullptr;
    b3d.pixelShaders[0].pPixelShader = nullptr;
    b3d.pixelShaders[kMaxVertexShaders - 1].pPixelShader = nullptr;

    b3d.clearLastDiagnosticContext();
    EXPECT_EQ(b3d.vertexShaderExist(0), 0);
    EXPECT_EQ(b3d.LastError(), 0u);
    EXPECT_EQ(b3d.vertexShaderExist(kMaxVertexShaders - 1), 0);
    EXPECT_EQ(b3d.LastError(), 0u);
    EXPECT_EQ(b3d.pixelShaderExist(0), 0);
    EXPECT_EQ(b3d.LastError(), 0u);
    EXPECT_EQ(b3d.pixelShaderExist(kMaxVertexShaders - 1), 0);
    EXPECT_EQ(b3d.LastError(), 0u);

    b3d.vertexShaders[0].pVertexShader = &dummyMarker;
    b3d.vertexShaders[kMaxVertexShaders - 1].pVertexShader = &dummyMarker;
    b3d.pixelShaders[0].pPixelShader = &dummyMarker;
    b3d.pixelShaders[kMaxVertexShaders - 1].pPixelShader = &dummyMarker;

    EXPECT_EQ(b3d.vertexShaderExist(0), 1);
    EXPECT_EQ(b3d.vertexShaderExist(kMaxVertexShaders - 1), 1);
    EXPECT_EQ(b3d.pixelShaderExist(0), 1);
    EXPECT_EQ(b3d.pixelShaderExist(kMaxVertexShaders - 1), 1);
    EXPECT_EQ(b3d.pickResult->iObjectID, 0);
    EXPECT_EQ(*b3d.nodeTreeSubDivCount, 0);

    // Clear fake pointers before invoking DeleteVertexShader/stream allocation.
    b3d.vertexShaders[0] = {};
    b3d.vertexShaders[kMaxVertexShaders - 1] = {};
    b3d.pixelShaders[0] = {};
    b3d.pixelShaders[kMaxVertexShaders - 1] = {};

    // Uninitialized slot with iPos == 0 must reject with 7704 rather than indexing pDecArray[-1].
    b3d.clearLastDiagnosticContext();
    const DWORD nullStreamZeroExc = CallStreamWithSeh(b3d.setVertexShaderStream, 0, 0, 0, 2);
    const uint32_t nullStreamZeroErr = b3d.LastError();
    EXPECT_EQ(nullStreamZeroExc, 0u) << "SetVertexShaderStream(0, 0, ...) crashed indexing NULL[-1]";
    EXPECT_EQ(nullStreamZeroErr, kErrB3DVShaderStreamPosInvalid);

    // Only exercise allocated iPos == 0 once the underflow guard is proven safe above.
    if (nullStreamZeroExc == 0u && nullStreamZeroErr == kErrB3DVShaderStreamPosInvalid) {
        b3d.clearLastDiagnosticContext();
        EXPECT_EQ(CallStreamCountWithSeh(b3d.setVertexShaderStreamCount, 0, 1), 0u);
        EXPECT_EQ(b3d.LastError(), 0u);

        b3d.clearLastDiagnosticContext();
        EXPECT_EQ(CallStreamWithSeh(b3d.setVertexShaderStream, 0, 0, 0, 2), 0u);
        EXPECT_EQ(b3d.LastError(), kErrB3DVShaderStreamPosInvalid);

        b3d.clearLastDiagnosticContext();
        EXPECT_EQ(CallStreamWithSeh(b3d.setVertexShaderStream, 0, 1, 0, 2), 0u);
        EXPECT_EQ(b3d.LastError(), 0u);

        b3d.clearLastDiagnosticContext();
        EXPECT_EQ(CallStreamWithSeh(b3d.setVertexShaderStream, 0, 2, 0, 2), 0u);
        EXPECT_EQ(b3d.LastError(), kErrB3DVShaderStreamPosInvalid);

        b3d.clearLastDiagnosticContext();
        EXPECT_EQ(CallStreamCountWithSeh(b3d.setVertexShaderStreamCount, kMaxVertexShaders - 1, 1), 0u);
        EXPECT_EQ(b3d.LastError(), 0u);

        b3d.deleteVertexShader(0);
        b3d.deleteVertexShader(kMaxVertexShaders - 1);
    }

    b3d.vertexShaders[0] = savedVs0;
    b3d.vertexShaders[kMaxVertexShaders - 1] = savedVsLast;
    b3d.pixelShaders[0] = savedPs0;
    b3d.pixelShaders[kMaxVertexShaders - 1] = savedPsLast;
    *b3d.pickResult = savedPick;
    *b3d.nodeTreeSubDivCount = savedSubDiv;
}

namespace {

constexpr DWORD kMaxTextureCount = 8;

struct RecordingD3D9Device final : public IDirect3DDevice9 {
    std::vector<DWORD> samplerStages;
    std::vector<std::pair<DWORD, DWORD>> colorOps;  // (stage, value)
    std::vector<DWORD> restoredMagStages;
    DWORD maxStageSeen = 0;
    bool anyStageOutOfRange = false;

    void RecordStage(DWORD stage) {
        if (stage > maxStageSeen) maxStageSeen = stage;
        if (stage >= kMaxTextureCount) anyStageOutOfRange = true;
    }

    void Clear() {
        samplerStages.clear();
        colorOps.clear();
        restoredMagStages.clear();
        maxStageSeen = 0;
        anyStageOutOfRange = false;
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    // IDirect3DDevice9 (only SetSamplerState / SetTextureStageState record state)
    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override { return S_OK; }
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override { return 0; }
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT, D3DDISPLAYMODE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT, UINT, IDirect3DSurface9*) override { return S_OK; }
    void STDMETHODCALLTYPE SetCursorPosition(int, int, DWORD) override {}
    BOOL STDMETHODCALLTYPE ShowCursor(BOOL) override { return FALSE; }
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS*, IDirect3DSwapChain9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT, IDirect3DSwapChain9**) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override { return 0; }
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Present(const RECT*, const RECT*, HWND, const RGNDATA*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT, D3DRASTER_STATUS*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(BOOL) override { return S_OK; }
    void STDMETHODCALLTYPE SetGammaRamp(UINT, DWORD, const D3DGAMMARAMP*) override {}
    void STDMETHODCALLTYPE GetGammaRamp(UINT, D3DGAMMARAMP*) override {}
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9*, const RECT*, IDirect3DSurface9*, const POINT*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9*, IDirect3DBaseTexture9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9*, IDirect3DSurface9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT, IDirect3DSurface9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9*, const RECT*, IDirect3DSurface9*, const RECT*, D3DTEXTUREFILTERTYPE) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9*, const RECT*, D3DCOLOR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT, UINT, D3DFORMAT, D3DPOOL, IDirect3DSurface9**, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD, IDirect3DSurface9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD, IDirect3DSurface9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BeginScene() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EndScene() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Clear(DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE, const D3DMATRIX*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE, D3DMATRIX*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE, const D3DMATRIX*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetLight(DWORD, const D3DLIGHT9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLight(DWORD, D3DLIGHT9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD, BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD, BOOL*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD, const float*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD, float*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE, DWORD*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE, IDirect3DStateBlock9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD, IDirect3DBaseTexture9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD, IDirect3DBaseTexture9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD, D3DTEXTURESTAGESTATETYPE, DWORD*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) override {
        RecordStage(stage);
        if (type == D3DTSS_COLOROP) {
            colorOps.emplace_back(stage, value);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD, D3DSAMPLERSTATETYPE, DWORD*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD) override {
        RecordStage(sampler);
        if (type == D3DSAMP_MAGFILTER) {
            restoredMagStages.push_back(sampler);
        }
        if (std::find(samplerStages.begin(), samplerStages.end(), sampler) == samplerStages.end()) {
            samplerStages.push_back(sampler);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT, const PALETTEENTRY*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT, PALETTEENTRY*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL) override { return S_OK; }
    BOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override { return FALSE; }
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float) override { return S_OK; }
    float STDMETHODCALLTYPE GetNPatchMode() override { return 0.0f; }
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE, UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE, UINT, const void*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*, D3DFORMAT, const void*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer9*, IDirect3DVertexDeclaration9*, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9*, IDirect3DVertexDeclaration9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD*, IDirect3DVertexShader9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT, const float*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT, float*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT, const int*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT, int*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT, const BOOL*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT, BOOL*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT, IDirect3DVertexBuffer9*, UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT, IDirect3DVertexBuffer9**, UINT*, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD*, IDirect3DPixelShader9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT, const float*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT, float*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT, const int*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT, int*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT, const BOOL*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT, BOOL*, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT, const float*, const D3DRECTPATCH_INFO*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT, const float*, const D3DTRIPATCH_INFO*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE, IDirect3DQuery9**) override { return E_NOTIMPL; }
};

struct Basic3DObjectManagerSymbols {
    HMODULE module = nullptr;
    void* objectManager = nullptr;
    IDirect3DDevice9** d3dDevice = nullptr;
    bool (*setMeshTextureStates)(void*, sMesh*) = nullptr;
    bool (*postDrawRestores)(void*) = nullptr;
    int (*getLimbTextureEx)(int, int, int) = nullptr;
    void* objectListPtrSlot = nullptr;
    int* objectListCountSlot = nullptr;

    ~Basic3DObjectManagerSymbols() {
        if (module) FreeLibrary(module);
    }
};

bool LoadBasic3DObjectManagerSymbols(Basic3DObjectManagerSymbols& out) {
    const fs::path dllPath = ResolveBasic3DDllPath();
    EXPECT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();
    if (!fs::exists(dllPath)) return false;

    out.module = LoadLibraryA(dllPath.string().c_str());
    EXPECT_NE(out.module, nullptr) << "LoadLibrary failed for " << dllPath.string();
    if (!out.module) return false;

    out.objectManager = reinterpret_cast<void*>(
        GetProcAddress(out.module, "?m_ObjectManager@@3VCObjectManager@@A"));
    out.d3dDevice = reinterpret_cast<IDirect3DDevice9**>(
        GetProcAddress(out.module, "?m_pD3D@@3PEAUIDirect3DDevice9@@EA"));
    out.setMeshTextureStates = reinterpret_cast<bool (*)(void*, sMesh*)>(
        GetProcAddress(out.module, "?SetMeshTextureStates@CObjectManager@@QEAA_NPEAUsMesh@@@Z"));
    out.postDrawRestores = reinterpret_cast<bool (*)(void*)>(
        GetProcAddress(out.module, "?PostDrawRestores@CObjectManager@@QEAA_NXZ"));
    out.getLimbTextureEx = reinterpret_cast<int (*)(int, int, int)>(
        GetProcAddress(out.module, "?GetLimbTextureEx@@YAHHHH@Z"));
    out.objectListPtrSlot = reinterpret_cast<void*>(
        GetProcAddress(out.module, "?g_ObjectList@@3PEAPEAUsObject@@EA"));
    out.objectListCountSlot = reinterpret_cast<int*>(
        GetProcAddress(out.module, "?g_iObjectListCount@@3HA"));

    EXPECT_NE(out.objectManager, nullptr);
    EXPECT_NE(out.d3dDevice, nullptr);
    EXPECT_NE(out.setMeshTextureStates, nullptr);
    EXPECT_NE(out.postDrawRestores, nullptr);
    EXPECT_NE(out.getLimbTextureEx, nullptr);
    EXPECT_NE(out.objectListPtrSlot, nullptr);
    EXPECT_NE(out.objectListCountSlot, nullptr);
    return out.objectManager && out.d3dDevice && out.setMeshTextureStates &&
           out.postDrawRestores && out.getLimbTextureEx &&
           out.objectListPtrSlot && out.objectListCountSlot;
}

DWORD CallSetMeshTextureStatesWithSeh(bool (*fn)(void*, sMesh*), void* mgr, sMesh* mesh, bool* outRet) {
    __try {
        *outRet = fn(mgr, mesh);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

DWORD CallGetLimbTextureExWithSeh(int (*fn)(int, int, int), int id, int limb, int stage, int* outRet) {
    __try {
        *outRet = fn(id, limb, stage);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

}  // namespace

TEST(Basic3DTextureStatesTest, ClampsTextureCountAndSkipsOutOfRangeStages) {
    Basic3DObjectManagerSymbols b3d;
    ASSERT_TRUE(LoadBasic3DObjectManagerSymbols(b3d));

    RecordingD3D9Device mock;
    IDirect3DDevice9* savedDevice = *b3d.d3dDevice;
    *b3d.d3dDevice = &mock;

    alignas(sMesh) unsigned char meshBuf[sizeof(sMesh)]{};
    auto* mesh = reinterpret_cast<sMesh*>(meshBuf);
    alignas(sTexture) unsigned char texBuf[sizeof(sTexture) * 12]{};
    auto* textures = reinterpret_cast<sTexture*>(texBuf);

    for (DWORD i = 0; i < 12; ++i) {
        textures[i].dwStage = i;
        textures[i].dwBlendMode = D3DTOP_MODULATE;
        textures[i].dwBlendArg1 = D3DTA_TEXTURE;
        textures[i].dwBlendArg2 = D3DTA_DIFFUSE;
    }

    // 1. dwTextureCount > MAXTEXTURECOUNT (12 > 8): must clamp to stages 0..7.
    mesh->dwTextureCount = 12;
    mesh->pTextures = textures;
    bool ret12 = false;
    mock.Clear();
    const DWORD exc12 = CallSetMeshTextureStatesWithSeh(b3d.setMeshTextureStates, b3d.objectManager, mesh, &ret12);
    const bool oob12 = mock.anyStageOutOfRange;
    const DWORD maxStage12 = mock.maxStageSeen;

    // 2. Null pTextures with non-zero dwTextureCount must not crash.
    mesh->dwTextureCount = 2;
    mesh->pTextures = nullptr;
    bool retNull = false;
    mock.Clear();
    const DWORD excNull = CallSetMeshTextureStatesWithSeh(b3d.setMeshTextureStates, b3d.objectManager, mesh, &retNull);

    // 3. Stage >= MAXTEXTURECOUNT (12) inside an in-range entry must be skipped.
    textures[0].dwStage = 12;
    mesh->dwTextureCount = 1;
    mesh->pTextures = textures;
    bool retBadStage = false;
    mock.Clear();
    const DWORD excBadStage = CallSetMeshTextureStatesWithSeh(b3d.setMeshTextureStates, b3d.objectManager, mesh, &retBadStage);
    const bool oobBadStage = mock.anyStageOutOfRange;
    textures[0].dwStage = 0;

    // 4. Transition from 8 textures -> 1 texture must disable stages 1..7 (including stage 7).
    mesh->dwTextureCount = 8;
    mesh->pTextures = textures;
    bool ret8 = false;
    mock.Clear();
    (void)CallSetMeshTextureStatesWithSeh(b3d.setMeshTextureStates, b3d.objectManager, mesh, &ret8);

    mesh->dwTextureCount = 1;
    bool ret1 = false;
    mock.Clear();
    (void)CallSetMeshTextureStatesWithSeh(b3d.setMeshTextureStates, b3d.objectManager, mesh, &ret1);
    const bool disabledStage7 = std::find(
        mock.colorOps.begin(), mock.colorOps.end(),
        std::make_pair(DWORD{7}, DWORD{D3DTOP_DISABLE})) != mock.colorOps.end();

    // 5. PostDrawRestores must restore all MAXTEXTURECOUNT (0..7), including stage 7.
    mock.Clear();
    const bool restored = b3d.postDrawRestores(b3d.objectManager);
    const bool restoredStage7 = std::find(
        mock.restoredMagStages.begin(), mock.restoredMagStages.end(), DWORD{7}) != mock.restoredMagStages.end();

    // Reset cached stage count and restore D3D pointer before assertions.
    mesh->dwTextureCount = 0;
    mesh->pTextures = nullptr;
    bool retReset = false;
    (void)CallSetMeshTextureStatesWithSeh(b3d.setMeshTextureStates, b3d.objectManager, mesh, &retReset);
    *b3d.d3dDevice = savedDevice;

    EXPECT_EQ(exc12, 0u);
    EXPECT_TRUE(ret12);
    EXPECT_FALSE(oob12) << "SetMeshTextureStates touched stage " << maxStage12 << " (>= MAXTEXTURECOUNT=8)";
    EXPECT_LE(maxStage12, kMaxTextureCount - 1);

    EXPECT_EQ(excNull, 0u) << "SetMeshTextureStates crashed with null pTextures and dwTextureCount=2";
    EXPECT_TRUE(retNull);

    EXPECT_EQ(excBadStage, 0u);
    EXPECT_TRUE(retBadStage);
    EXPECT_FALSE(oobBadStage) << "SetMeshTextureStates passed dwStage=12 (>= MAXTEXTURECOUNT=8) to fixed-function D3D";

    EXPECT_TRUE(ret8);
    EXPECT_TRUE(ret1);
    EXPECT_TRUE(disabledStage7) << "SetMeshTextureStates failed to disable stage 7 after an 8-texture mesh";

    EXPECT_TRUE(restored);
    EXPECT_TRUE(restoredStage7) << "PostDrawRestores stopped before stage 7 (< MAXTEXTURECOUNT=8)";
}

TEST(Basic3DTextureStatesTest, GetLimbTextureExRejectsOutOfRangeStage) {
    Basic3DObjectManagerSymbols b3d;
    ASSERT_TRUE(LoadBasic3DObjectManagerSymbols(b3d));

    // Set up a minimal object 1 / frame 0 / mesh with 2 textures.
    alignas(sTexture) unsigned char texBuf[sizeof(sTexture) * 2]{};
    auto* textures = reinterpret_cast<sTexture*>(texBuf);
    textures[0].iImageID = 101;
    textures[1].iImageID = 202;

    alignas(sMesh) unsigned char meshBuf[sizeof(sMesh)]{};
    auto* mesh = reinterpret_cast<sMesh*>(meshBuf);
    mesh->dwTextureCount = 2;
    mesh->pTextures = textures;

    alignas(sFrame) unsigned char frameBuf[sizeof(sFrame)]{};
    auto* frame = reinterpret_cast<sFrame*>(frameBuf);
    frame->pMesh = mesh;

    sFrame* frameList[1] = {frame};

    alignas(sObject) unsigned char objBuf[sizeof(sObject)]{};
    auto* obj = reinterpret_cast<sObject*>(objBuf);
    obj->pFrame = frame;
    obj->iFrameCount = 1;
    obj->ppFrameList = frameList;

    sObject* objList[2] = {nullptr, obj};

    auto** objectListSlot = reinterpret_cast<sObject***>(b3d.objectListPtrSlot);
    sObject** savedList = *objectListSlot;
    int savedCount = *b3d.objectListCountSlot;
    *objectListSlot = objList;
    *b3d.objectListCountSlot = 2;

    int tex0 = -1, tex1 = -1, texNeg = -1, texHigh = -1;
    const DWORD exc0 = CallGetLimbTextureExWithSeh(b3d.getLimbTextureEx, 1, 0, 0, &tex0);
    const DWORD exc1 = CallGetLimbTextureExWithSeh(b3d.getLimbTextureEx, 1, 0, 1, &tex1);
    const DWORD excNeg = CallGetLimbTextureExWithSeh(b3d.getLimbTextureEx, 1, 0, -1, &texNeg);
    const DWORD excHigh = CallGetLimbTextureExWithSeh(b3d.getLimbTextureEx, 1, 0, 999999, &texHigh);

    *objectListSlot = savedList;
    *b3d.objectListCountSlot = savedCount;

    EXPECT_EQ(exc0, 0u);
    EXPECT_EQ(tex0, 101);
    EXPECT_EQ(exc1, 0u);
    EXPECT_EQ(tex1, 202);
    EXPECT_EQ(excNeg, 0u) << "GetLimbTextureEx crashed on iTextureStage=-1 (&& bug at CObjectsC.cpp:9405)";
    EXPECT_EQ(texNeg, 0);
    EXPECT_EQ(excHigh, 0u) << "GetLimbTextureEx crashed on iTextureStage=999999 (&& bug at CObjectsC.cpp:9405)";
    EXPECT_EQ(texHigh, 0);
}
