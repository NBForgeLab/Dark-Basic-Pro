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
