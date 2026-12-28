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

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>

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
