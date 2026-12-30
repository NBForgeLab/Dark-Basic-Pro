// test_lightmapper.cpp
// Regression tests for:
//   1. DBProSystemDebug.dll DLLLoad 64-bit pointer truncation (CSystemC.cpp:745)
//   2. LightMapper.dll lifecycle/reset/thread-join safety (bLightmapInProgress,
//      LMReset joining pLMThread & workers, SharedData atomics).
//
// Env overrides (optional):
//   DBP_SYSTEM_DLL_PATH       - path to DBProSystemDebug.dll
//   DBP_LIGHTMAPPER_DLL_PATH  - path to LightMapper.dll
//   DBP_BASIC3D_DLL_PATH      - path to DBProBasic3DDebug.dll

#include <gtest/gtest.h>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "DBOData.h"
#include "globstruct.h"
#include "../Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/DarkLIGHTS/LMGlobal.h"

TEST(LightMapperX64Test, EscapeCancellationRequiresKeyCurrentlyDown) {
    EXPECT_FALSE(darklights::EscapeDown(0));
    EXPECT_FALSE(darklights::EscapeDown(1)); // A previous key press, already released.
    EXPECT_TRUE(darklights::EscapeDown(static_cast<SHORT>(0x8000)));
    EXPECT_TRUE(darklights::EscapeDown(static_cast<SHORT>(0x8001)));
}

TEST(LightMapperX64Test, TransparentCollisionIsDecidedPerMesh) {
    for (int mode : {1, 2, 3}) {
        EXPECT_FALSE(darklights::UseTransparentFaces(mode, false, 32, 6, 7));
        EXPECT_TRUE(darklights::UseTransparentFaces(mode, true, 32, 6, 7));
        EXPECT_FALSE(darklights::UseTransparentFaces(mode, true, 32, 0, 0));
        EXPECT_FALSE(darklights::UseTransparentFaces(mode, true, 32, 7, 8));
        EXPECT_TRUE(darklights::UseTransparentFaces(mode, true, 32, 6, 7));
    }
    int opaque = 0;
    EXPECT_FALSE(darklights::UseTransparentFaces(opaque, true, 32, 6, 7));
}

namespace fs = std::filesystem;

namespace {

std::atomic<int64_t> g_liveStrings{0};

void NoopUpdateFilename(LPSTR) {}
void NoopDecrypt(LPSTR) {}
void NoopEncrypt(LPSTR) {}
void TestCreateDeleteString(DWORD_PTR* pdwPtr, DWORD dwSize) {
    if (!pdwPtr) return;
    if (*pdwPtr) {
        HeapFree(GetProcessHeap(), 0, reinterpret_cast<LPVOID>(*pdwPtr));
        *pdwPtr = 0;
        g_liveStrings.fetch_sub(1, std::memory_order_relaxed);
    }
    if (dwSize > 0) {
        void* p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, dwSize);
        *pdwPtr = reinterpret_cast<DWORD_PTR>(p);
        if (p) g_liveStrings.fetch_add(1, std::memory_order_relaxed);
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

fs::path ResolveDllPath(const char* envName, const char* fileName) {
    if (const char* overridePath = std::getenv(envName); overridePath && *overridePath) {
        return fs::path(overridePath);
    }
    const fs::path exeDir = [] {
        char buf[MAX_PATH] = {};
        DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
        return fs::path(std::string(buf, n)).parent_path();
    }();
    const fs::path candidates[] = {
        exeDir / "plugins" / fileName,
        exeDir / fileName,
        fs::path(DBP_TEST_SOURCE_ROOT) / "out/build/windows-x64-release/bin/Release/plugins" / fileName,
        fs::path(DBP_TEST_SOURCE_ROOT) / "Install/Compiler/plugins" / fileName,
    };
    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(c, ec)) return c;
    }
    return candidates[2];
}

struct SyntheticTex2Vertex {
    float x, y, z;
    float nx, ny, nz;
    float u0, v0;
    float u1, v1;
};

struct SyntheticObject {
    std::vector<uint8_t> objBuf;
    std::vector<std::vector<uint8_t>> frameBufs;
    std::vector<std::vector<uint8_t>> meshBufs;
    std::vector<sFrame*> framePtrs;
    std::vector<sMesh*> meshPtrs;
    std::vector<std::vector<SyntheticTex2Vertex>> verts;
    std::vector<std::vector<WORD>> indices;

    sObject* Ptr() { return reinterpret_cast<sObject*>(objBuf.data()); }

    explicit SyntheticObject(int limbCount, int gridSide = 1) {
        objBuf.assign(sizeof(sObject), 0);
        frameBufs.assign(limbCount, std::vector<uint8_t>(sizeof(sFrame), 0));
        meshBufs.assign(limbCount, std::vector<uint8_t>(sizeof(sMesh), 0));
        framePtrs.resize(limbCount);
        meshPtrs.resize(limbCount);
        verts.resize(limbCount);
        indices.resize(limbCount);

        for (int f = 0; f < limbCount; ++f) {
            const float zBase = static_cast<float>(f) * 20.0f;
            auto& v = verts[f];
            auto& idx = indices[f];
            for (int y = 0; y < gridSide; ++y) {
                for (int x = 0; x < gridSide; ++x) {
                    const float x0 = static_cast<float>(x) * 40.0f;
                    const float y0 = static_cast<float>(y) * 40.0f;
                    const WORD base = static_cast<WORD>(v.size());
                    v.push_back({x0, y0, zBase, 0, 0, -1, 0, 0, 0, 0});
                    v.push_back({x0 + 40.0f, y0, zBase, 0, 0, -1, 1, 0, 1, 0});
                    v.push_back({x0 + 40.0f, y0 + 40.0f, zBase, 0, 0, -1, 1, 1, 1, 1});
                    v.push_back({x0, y0 + 40.0f, zBase, 0, 0, -1, 0, 1, 0, 1});
                    idx.push_back(base);
                    idx.push_back(static_cast<WORD>(base + 1));
                    idx.push_back(static_cast<WORD>(base + 2));
                    idx.push_back(base);
                    idx.push_back(static_cast<WORD>(base + 2));
                    idx.push_back(static_cast<WORD>(base + 3));
                }
            }

            sMesh& m = *reinterpret_cast<sMesh*>(meshBufs[f].data());
            m.pVertexData = reinterpret_cast<BYTE*>(v.data());
            m.pIndices = idx.data();
            m.dwFVF = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX2;
            m.dwFVFOriginal = m.dwFVF;
            m.dwFVFSize = sizeof(SyntheticTex2Vertex);
            m.dwVertexCount = static_cast<DWORD>(v.size());
            m.dwIndexCount = static_cast<DWORD>(idx.size());
            m.iPrimitiveType = D3DPT_TRIANGLELIST;
            m.dwTextureCount = 2;

            sFrame& fr = *reinterpret_cast<sFrame*>(frameBufs[f].data());
            fr.pMesh = &m;
            fr.matOriginal._11 = fr.matOriginal._22 = fr.matOriginal._33 = fr.matOriginal._44 = 1.0f;
            fr.matCombined = fr.matOriginal;
            fr.matAbsoluteWorld = fr.matOriginal;
            fr.matTransformed = fr.matOriginal;

            framePtrs[f] = &fr;
            meshPtrs[f] = &m;
        }

        sObject& obj = *Ptr();
        obj.iFrameCount = limbCount;
        obj.iMeshCount = limbCount;
        obj.ppFrameList = framePtrs.data();
        obj.ppMeshList = meshPtrs.data();
        obj.pFrame = framePtrs[0];
        obj.position.matWorld._11 = obj.position.matWorld._22 =
            obj.position.matWorld._33 = obj.position.matWorld._44 = 1.0f;
        obj.position.vecScale.x = 1.0f;
        obj.position.vecScale.y = 1.0f;
        obj.position.vecScale.z = 1.0f;
    }
};

// Invoke a potentially-faulting function inside SEH so the test reports the
// exact exception code rather than crashing the test runner.
static DWORD CallDllLoadWithSeh(void (*fn)(DWORD_PTR, int), DWORD_PTR name, int id) {
    __try {
        fn(name, id);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

}  // namespace

TEST(SystemPluginX64Test, DllLoadPreservesFull64BitFilenamePointer) {
    const fs::path dllPath = ResolveDllPath("DBP_SYSTEM_DLL_PATH", "DBProSystemDebug.dll");
    ASSERT_TRUE(fs::exists(dllPath)) << "Missing: " << dllPath.string();

    HMODULE hSys = LoadLibraryA(dllPath.string().c_str());
    ASSERT_NE(hSys, nullptr) << "LoadLibrary failed for " << dllPath.string();

    using FnPassCore = void (*)(LPVOID);
    using FnDllLoad = void (*)(DWORD_PTR, int);
    using FnDllExist = int (*)(int);
    using FnDllCallExist = int (*)(int, DWORD_PTR);
    using FnCallDll1 = DWORD_PTR (*)(int, DWORD_PTR, DWORD);
    using FnDllDelete = void (*)(int);

    auto pPassCore = reinterpret_cast<FnPassCore>(GetProcAddress(hSys, "?PassCoreData@@YAXPEAX@Z"));
    auto pDllLoad = reinterpret_cast<FnDllLoad>(GetProcAddress(hSys, "?DLLLoad@@YAX_KH@Z"));
    auto pDllExist = reinterpret_cast<FnDllExist>(GetProcAddress(hSys, "?DLLExist@@YAHH@Z"));
    auto pDllCallExist = reinterpret_cast<FnDllCallExist>(GetProcAddress(hSys, "?DLLCallExist@@YAHH_K@Z"));
    auto pCallDll1 = reinterpret_cast<FnCallDll1>(GetProcAddress(hSys, "?CallDLL@@YA_KH_KK@Z"));
    auto pDllDelete = reinterpret_cast<FnDllDelete>(GetProcAddress(hSys, "?DLLDelete@@YAXH@Z"));

    ASSERT_NE(pPassCore, nullptr);
    ASSERT_NE(pDllLoad, nullptr);
    ASSERT_NE(pDllExist, nullptr);
    ASSERT_NE(pDllCallExist, nullptr);
    ASSERT_NE(pCallDll1, nullptr);
    ASSERT_NE(pDllDelete, nullptr);

    pPassCore(&GetTestGlob());

    char dllName[] = "Kernel32.dll";
    // Confirm the stack buffer is actually above 4 GB so truncation faults.
    ASSERT_GT(reinterpret_cast<uintptr_t>(dllName), 0xFFFFFFFFULL);

    const DWORD exc = CallDllLoadWithSeh(pDllLoad, reinterpret_cast<DWORD_PTR>(dllName), 1);
    EXPECT_EQ(exc, 0u) << "DLLLoad faulted with exception 0x" << std::hex << exc;
    if (exc == 0u) {
        EXPECT_EQ(pDllExist(1), 1);
        char fnName[] = "Sleep";
        EXPECT_EQ(pDllCallExist(1, reinterpret_cast<DWORD_PTR>(fnName)), 1);
        pCallDll1(1, reinterpret_cast<DWORD_PTR>(fnName), 1);
        pDllDelete(1);
        EXPECT_EQ(pDllExist(1), 0);
    }
    FreeLibrary(hSys);
}

TEST(LightMapperX64Test, ResetClearsObjectsAndJoinsWorkerThreads) {
    const fs::path b3dPath = ResolveDllPath("DBP_BASIC3D_DLL_PATH", "DBProBasic3DDebug.dll");
    const fs::path lmPath = ResolveDllPath("DBP_LIGHTMAPPER_DLL_PATH", "LightMapper.dll");
    ASSERT_TRUE(fs::exists(b3dPath)) << "Missing: " << b3dPath.string();
    ASSERT_TRUE(fs::exists(lmPath)) << "Missing: " << lmPath.string();

    SetDllDirectoryA(b3dPath.parent_path().string().c_str());
    HMODULE hB3D = LoadLibraryA(b3dPath.string().c_str());
    HMODULE hLM = LoadLibraryA(lmPath.string().c_str());
    ASSERT_NE(hB3D, nullptr);
    ASSERT_NE(hLM, nullptr);

    using FnPassCore = void (*)(LPVOID);
    using FnVoid = void (*)();
    using FnAddCol = void (*)(sObject*, int);
    using FnAddLM = void (*)(int, sObject*, int, int, int, int);
    using FnAddLight = void (*)(float, float, float, float, float, float, float, float, float);
    using FnBuildLMThread = void (*)(int, float, int, int);
    using FnGetComplete = int (*)();
    using FnGetStatus = LPSTR (*)();

    if (auto p = reinterpret_cast<FnPassCore>(GetProcAddress(hB3D, "?ReceiveCoreDataPtr@@YAXPEAX@Z"))) p(&GetTestGlob());
    if (auto p = reinterpret_cast<FnPassCore>(GetProcAddress(hLM, "?ReceiveCoreDataPtr@@YAXPEAX@Z"))) p(&GetTestGlob());

    auto pStart = reinterpret_cast<FnVoid>(GetProcAddress(hLM, "?LMStart@@YAXXZ"));
    auto pReset = reinterpret_cast<FnVoid>(GetProcAddress(hLM, "?LMReset@@YAXXZ"));
    auto pAddCol = reinterpret_cast<FnAddCol>(GetProcAddress(hLM, "?LMAddCollisionObject@@YAXPEAUsObject@@H@Z"));
    auto pAddLM = reinterpret_cast<FnAddLM>(GetProcAddress(hLM, "?LMAddLightMapObject@@YAXHPEAUsObject@@HHHH@Z"));
    auto pBuildCol = reinterpret_cast<FnVoid>(GetProcAddress(hLM, "?LMBuildCollisionData@@YAXXZ"));
    auto pAddLight = reinterpret_cast<FnAddLight>(GetProcAddress(hLM, "?LMAddCustomPointLight@@YAXMMMMMMMMM@Z"));
    auto pBuildThread = reinterpret_cast<FnBuildLMThread>(GetProcAddress(hLM, "?LMBuildLightMapsThread@@YAXHMHH@Z"));
    auto pGetComplete = reinterpret_cast<FnGetComplete>(GetProcAddress(hLM, "?LMGetComplete@@YAHXZ"));
    auto pGetStatus = reinterpret_cast<FnGetStatus>(GetProcAddress(hLM, "?LMGetStatus@@YAPEADXZ"));
    ASSERT_NE(pStart, nullptr);
    ASSERT_NE(pReset, nullptr);
    ASSERT_NE(pAddCol, nullptr);
    ASSERT_NE(pAddLM, nullptr);
    ASSERT_NE(pBuildCol, nullptr);
    ASSERT_NE(pAddLight, nullptr);
    ASSERT_NE(pBuildThread, nullptr);
    ASSERT_NE(pGetComplete, nullptr);
    ASSERT_NE(pGetStatus, nullptr);

    // Also verify reset clears iTotalLMObjects deterministically by checking
    // the exact total encoded in LMGetStatus after calling LMBuildLightMapsThread.
    SyntheticObject scene(12, 6);

    // Run 3 full cycles and confirm LMReset actually cleared the previous 12 limbs.
    for (int iter = 0; iter < 3; ++iter) {
        pStart();
        pAddLight(80.0f, 80.0f, -60.0f, 600.0f, 12000.0f, 16000.0f / (600.0f * 600.0f), 1.0f, 1.0f, 1.0f);
        pAddCol(scene.Ptr(), 0);
        pAddLM(70000, scene.Ptr(), 0, 0, 0, 0);
        pBuildCol();
        pBuildThread(512, 0.5f, 1, 4);

        bool sawMoreThan12 = false;
        std::string lastStatus;
        while (pGetComplete() == 0) {
            LPSTR s = pGetStatus();
            if (s) {
                lastStatus = s;
                if (lastStatus.find("/12]") == std::string::npos &&
                    lastStatus.find('/') != std::string::npos) {
                    sawMoreThan12 = true;
                }
                DWORD_PTR sp = reinterpret_cast<DWORD_PTR>(s);
                TestCreateDeleteString(&sp, 0);
            }
            Sleep(1);
        }
        pReset();
        EXPECT_FALSE(sawMoreThan12) << "iter=" << iter << " status='" << lastStatus
                                    << "' proves LMReset failed to clear previous objects";
    }

    // Immediate LMReset while worker threads are active must terminate & join cleanly.
    for (int iter = 0; iter < 5; ++iter) {
        pStart();
        pAddLight(80.0f, 80.0f, -60.0f, 600.0f, 12000.0f, 16000.0f / (600.0f * 600.0f), 1.0f, 1.0f, 1.0f);
        pAddCol(scene.Ptr(), 0);
        pAddLM(70000, scene.Ptr(), 0, 0, 0, 0);
        pBuildCol();
        pBuildThread(256, 0.5f, 1, 4);
        Sleep(1);
        pReset();
    }

    FreeLibrary(hLM);
    FreeLibrary(hB3D);
}

static DWORD CallTexNodeBackTrackWithSeh(bool (*fn)(void*), void* node) {
    __try {
        (void)fn(node);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

static DWORD CallLMTextureNewWithSeh(void (*fn)(void*, int, int), void* tex, int u, int v) {
    __try {
        fn(tex, u, v);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

static DWORD CallCreateTriOnlyWithSeh(void (*fn)(void*), void* obj) {
    __try {
        fn(obj);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

struct LightMapperFixture {
    HMODULE hB3D = nullptr;
    HMODULE hLM = nullptr;

    bool Load() {
        const fs::path b3dPath = ResolveDllPath("DBP_BASIC3D_DLL_PATH", "DBProBasic3DDebug.dll");
        const fs::path lmPath = ResolveDllPath("DBP_LIGHTMAPPER_DLL_PATH", "LightMapper.dll");
        if (!fs::exists(b3dPath) || !fs::exists(lmPath)) return false;
        SetDllDirectoryA(b3dPath.parent_path().string().c_str());
        hB3D = LoadLibraryA(b3dPath.string().c_str());
        hLM = LoadLibraryA(lmPath.string().c_str());
        if (!hB3D || !hLM) return false;
        if (auto p = reinterpret_cast<void (*)(LPVOID)>(GetProcAddress(hB3D, "?ReceiveCoreDataPtr@@YAXPEAX@Z"))) p(&GetTestGlob());
        if (auto p = reinterpret_cast<void (*)(LPVOID)>(GetProcAddress(hLM, "?ReceiveCoreDataPtr@@YAXPEAX@Z"))) p(&GetTestGlob());
        return true;
    }

    ~LightMapperFixture() {
        if (hLM) FreeLibrary(hLM);
        if (hB3D) FreeLibrary(hB3D);
    }
};

TEST(LightMapperX64Test, BakeResultSeparatesPollingFromCommitAndCancellation) {
    LightMapperFixture fx;
    ASSERT_TRUE(fx.Load());
    const auto start = reinterpret_cast<void(*)()>(GetProcAddress(fx.hLM, "?LMStart@@YAXXZ"));
    const auto reset = reinterpret_cast<void(*)()>(GetProcAddress(fx.hLM, "?LMReset@@YAXXZ"));
    const auto build = reinterpret_cast<void(*)(int,float,int,int)>(GetProcAddress(fx.hLM, "?LMBuildLightMapsThread@@YAXHMHH@Z"));
    const auto poll = reinterpret_cast<int(*)()>(GetProcAddress(fx.hLM, "?LMGetComplete@@YAHXZ"));
    const auto result = reinterpret_cast<int(*)()>(GetProcAddress(fx.hLM, "?LMGetBakeResult@@YAHXZ"));
    const auto cancel = reinterpret_cast<void(*)()>(GetProcAddress(fx.hLM, "?LMTerminateThread@@YAXXZ"));
    const auto finish = reinterpret_cast<void(*)()>(GetProcAddress(fx.hLM, "?LMCompleteLightMaps@@YAXXZ"));
    const auto setFolder = reinterpret_cast<void(*)(char*)>(GetProcAddress(fx.hLM, "?LMSetLightMapFolder@@YAXPEAD@Z"));
    ASSERT_TRUE(start && reset && build && poll && cancel && finish && setFolder);
    ASSERT_NE(result, nullptr);
    for (int expected : {-1, -2, 1}) {
        start();
        EXPECT_EQ(result(), 0);
        char current[] = ".\\";
        char invalid[] = "<invalid>\\";
        setFolder(expected == -2 ? invalid : current);
        build(32, 1.0f, 1, 2);
        for (int i = 0; !poll() && i < 5000; ++i) Sleep(1);
        ASSERT_TRUE(poll());
        EXPECT_EQ(result(), 0);
        if (expected == -1) cancel();
        finish();
        EXPECT_EQ(result(), expected);
        EXPECT_TRUE(poll());
        reset();
        EXPECT_EQ(result(), 0);
    }
}

TEST(LightMapperX64Test, LMGetStatusFreesOldDestStrAndMatchesStringTable) {
    LightMapperFixture fx;
    ASSERT_TRUE(fx.Load());

    auto pStart = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMStart@@YAXXZ"));
    auto pReset = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMReset@@YAXXZ"));
    auto pGetStatusDbp = reinterpret_cast<LPSTR (*)(DWORD_PTR)>(
        GetProcAddress(fx.hLM, "?LMGetStatus_DBP@@YAPEAD_K@Z"));
    auto pGetStatusLegacy = reinterpret_cast<LPSTR (*)(DWORD_PTR)>(
        GetProcAddress(fx.hLM, "?LMGetStatus@@YAPEADXZ"));
    ASSERT_NE(pStart, nullptr);
    ASSERT_NE(pReset, nullptr);
    ASSERT_NE(pGetStatusLegacy, nullptr);

    char rcStr[256] = {};
    ASSERT_GT(LoadStringA(fx.hLM, 118, rcStr, sizeof(rcStr)), 0);
    EXPECT_STREQ(rcStr, "LM Get Status[%S%?LMGetStatus_DBP@@YAPEAD_K@Z%");

    pStart();
    g_liveStrings.store(0, std::memory_order_relaxed);
    auto fn = pGetStatusDbp ? pGetStatusDbp : pGetStatusLegacy;

    LPSTR cur = nullptr;
    for (int i = 0; i < 20; ++i) {
        cur = fn(reinterpret_cast<DWORD_PTR>(cur));
        ASSERT_NE(cur, nullptr);
    }
    const int64_t liveAfterLoop = g_liveStrings.load(std::memory_order_relaxed);
    if (cur) {
        DWORD_PTR sp = reinterpret_cast<DWORD_PTR>(cur);
        TestCreateDeleteString(&sp, 0);
    }
    pReset();

    EXPECT_NE(pGetStatusDbp, nullptr) << "Missing ?LMGetStatus_DBP@@YAPEAD_K@Z export";
    EXPECT_EQ(liveAfterLoop, 1)
        << "LMGetStatus leaked previous destination strings across 20 polls (live=" << liveAfterLoop << ")";
}

TEST(LightMapperX64Test, LMGetPercentReturnsFloatBitsInEaxAndMatchesStringTable) {
    LightMapperFixture fx;
    ASSERT_TRUE(fx.Load());

    auto pStart = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMStart@@YAXXZ"));
    auto pReset = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMReset@@YAXXZ"));
    auto pGetPercentDbp = reinterpret_cast<DWORD (*)()>(
        GetProcAddress(fx.hLM, "?LMGetPercent_DBP@@YAKXZ"));
    auto pGetPercentFloat = reinterpret_cast<float (*)()>(
        GetProcAddress(fx.hLM, "?LMGetPercent@@YAMXZ"));
    ASSERT_NE(pStart, nullptr);
    ASSERT_NE(pReset, nullptr);
    ASSERT_NE(pGetPercentFloat, nullptr);

    char rcStr[256] = {};
    ASSERT_GT(LoadStringA(fx.hLM, 117, rcStr, sizeof(rcStr)), 0);
    EXPECT_STREQ(rcStr, "LM Get Percent[%F%?LMGetPercent_DBP@@YAKXZ%");

    pStart();
    // With g_pShared == nullptr, LMGetPercent returns -1.0f (0xBF800000).
    EXPECT_FLOAT_EQ(pGetPercentFloat(), -1.0f);

    auto fnAsDword = pGetPercentDbp
        ? pGetPercentDbp
        : reinterpret_cast<DWORD (*)()>(pGetPercentFloat);
    const DWORD eaxBits = fnAsDword();
    float fromEax = 0.0f;
    std::memcpy(&fromEax, &eaxBits, sizeof(fromEax));
    pReset();

    EXPECT_NE(pGetPercentDbp, nullptr) << "Missing ?LMGetPercent_DBP@@YAKXZ export";
    EXPECT_EQ(eaxBits, 0xBF800000u)
        << "EAX did not contain IEEE-754 bits for -1.0f (got 0x" << std::hex << eaxBits
        << ", float=" << fromEax << ")";
}

TEST(LightMapperX64Test, LMTexNodeBackTrackClearsDanglingPointersAndRecurses) {
    LightMapperFixture fx;
    ASSERT_TRUE(fx.Load());

    auto pCtor = reinterpret_cast<void (*)(void*, int, int, int, int)>(
        GetProcAddress(fx.hLM, "??0LMTexNode@@QEAA@HHHH@Z"));
    auto pDtor = reinterpret_cast<void (*)(void*)>(
        GetProcAddress(fx.hLM, "??1LMTexNode@@QEAA@XZ"));
    auto pAddPoly = reinterpret_cast<void* (*)(void*, int, int)>(
        GetProcAddress(fx.hLM, "?AddPoly@LMTexNode@@QEAAPEAV1@HH@Z"));
    auto pFinalise = reinterpret_cast<void (*)(void*)>(
        GetProcAddress(fx.hLM, "?Finalise@LMTexNode@@QEAAXXZ"));
    auto pBackTrack = reinterpret_cast<bool (*)(void*)>(
        GetProcAddress(fx.hLM, "?BackTrack@LMTexNode@@QEAA_NXZ"));
    ASSERT_NE(pCtor, nullptr);
    ASSERT_NE(pDtor, nullptr);
    ASSERT_NE(pAddPoly, nullptr);
    ASSERT_NE(pFinalise, nullptr);
    ASSERT_NE(pBackTrack, nullptr);

    // 1. Unfinalised node BackTrack must clear pLeftNode/pRightNode/bFilled so
    //    a second BackTrack + dtor does not double-free or fault.
    alignas(8) uint8_t unfinBuf[64] = {};
    pCtor(unfinBuf, 0, 0, 100, 100);
    ASSERT_NE(pAddPoly(unfinBuf, 50, 50), nullptr);
    EXPECT_TRUE(pBackTrack(unfinBuf));
    const bool bFilledAfter = unfinBuf[16] != 0;
    void* leftAfter = *reinterpret_cast<void**>(unfinBuf + 24);
    void* rightAfter = *reinterpret_cast<void**>(unfinBuf + 32);
    EXPECT_FALSE(bFilledAfter) << "BackTrack left bFilled=true on unfinalised node";
    EXPECT_EQ(leftAfter, nullptr) << "BackTrack left dangling pLeftNode";
    EXPECT_EQ(rightAfter, nullptr) << "BackTrack left dangling pRightNode";
    if (!bFilledAfter && leftAfter == nullptr && rightAfter == nullptr) {
        EXPECT_EQ(CallTexNodeBackTrackWithSeh(pBackTrack, unfinBuf), 0u);
        pDtor(unfinBuf);
    }

    // 2. Finalised root whose immediate children are finalised must still
    //    recurse to roll back unfinalised splits inside a grandchild leaf.
    alignas(8) uint8_t rootBuf[64] = {};
    pCtor(rootBuf, 0, 0, 100, 100);
    ASSERT_NE(pAddPoly(rootBuf, 60, 60), nullptr);
    pFinalise(rootBuf);
    // AddPoly(60,60) splits along the tie branch into pLeftNode=(0,60,60,40)
    // and pRightNode=(60,0,40,100). Split pLeftNode while leaving it finalised.
    ASSERT_NE(pAddPoly(rootBuf, 50, 40), nullptr);
    (void)pBackTrack(rootBuf);
    // If BackTrack recursed cleanly, the entire 60x40 left strip is free again.
    void* readded = pAddPoly(rootBuf, 60, 40);
    pDtor(rootBuf);
    EXPECT_NE(readded, nullptr)
        << "LMTexNode::BackTrack failed to recurse past finalised children";
}

TEST(LightMapperX64Test, BuildPolyListZeroAreaTriangleProducesFiniteNormal) {
    LightMapperFixture fx;
    ASSERT_TRUE(fx.Load());

    auto pStart = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMStart@@YAXXZ"));
    auto pReset = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMReset@@YAXXZ"));
    auto pAddLM = reinterpret_cast<void (*)(int, sObject*, int, int, int, int)>(
        GetProcAddress(fx.hLM, "?LMAddLightMapObject@@YAXHPEAUsObject@@HHHH@Z"));
    auto ppObjList = reinterpret_cast<void**>(
        GetProcAddress(fx.hLM, "?pLMObjectList@@3PEAVLMObject@@EA"));
    ASSERT_NE(pStart, nullptr);
    ASSERT_NE(pReset, nullptr);
    ASSERT_NE(pAddLM, nullptr);
    ASSERT_NE(ppObjList, nullptr);

    struct DegenerateVertex {
        float x, y, z;
        float u0, v0;
        float u1, v1;
    };
    DegenerateVertex verts[3] = {
        {10.0f, 20.0f, 30.0f, 0, 0, 0, 0},
        {10.0f, 20.0f, 30.0f, 1, 0, 1, 0},
        {10.0f, 20.0f, 30.0f, 0, 1, 0, 1},
    };
    WORD indices[3] = {0, 1, 2};

    std::vector<uint8_t> meshBuf(sizeof(sMesh), 0);
    std::vector<uint8_t> frameBuf(sizeof(sFrame), 0);
    std::vector<uint8_t> objBuf(sizeof(sObject), 0);
    sMesh& m = *reinterpret_cast<sMesh*>(meshBuf.data());
    m.pVertexData = reinterpret_cast<BYTE*>(verts);
    m.pIndices = indices;
    m.dwFVF = D3DFVF_XYZ | D3DFVF_TEX2;
    m.dwFVFOriginal = m.dwFVF;
    m.dwFVFSize = sizeof(DegenerateVertex);
    m.dwVertexCount = 3;
    m.dwIndexCount = 3;
    m.iPrimitiveType = D3DPT_TRIANGLELIST;
    m.dwTextureCount = 2;

    sFrame& fr = *reinterpret_cast<sFrame*>(frameBuf.data());
    fr.pMesh = &m;
    fr.matOriginal._11 = fr.matOriginal._22 = fr.matOriginal._33 = fr.matOriginal._44 = 1.0f;
    fr.matCombined = fr.matOriginal;
    fr.matAbsoluteWorld = fr.matOriginal;
    fr.matTransformed = fr.matOriginal;
    sFrame* framePtrs[1] = {&fr};
    sMesh* meshPtrs[1] = {&m};

    sObject& obj = *reinterpret_cast<sObject*>(objBuf.data());
    obj.iFrameCount = 1;
    obj.iMeshCount = 1;
    obj.ppFrameList = framePtrs;
    obj.ppMeshList = meshPtrs;
    obj.pFrame = &fr;
    obj.position.matWorld = fr.matOriginal;
    obj.position.vecScale.x = obj.position.vecScale.y = obj.position.vecScale.z = 1.0f;

    pStart();
    pAddLM(70000, &obj, 0, 0, 0, 0);
    ASSERT_NE(*ppObjList, nullptr);

    auto* lmObjBytes = reinterpret_cast<uint8_t*>(*ppObjList);
    auto* polyBytes = *reinterpret_cast<uint8_t**>(lmObjBytes + 56);
    ASSERT_NE(polyBytes, nullptr);

    const float* vert1 = reinterpret_cast<const float*>(polyBytes + 36);
    const float* normal = reinterpret_cast<const float*>(polyBytes + 72);
    const float d = *reinterpret_cast<const float*>(polyBytes + 108);

    // Self-check LMPoly layout before checking normal finiteness.
    ASSERT_FLOAT_EQ(vert1[0], 10.0f);
    ASSERT_FLOAT_EQ(vert1[1], 20.0f);
    ASSERT_FLOAT_EQ(vert1[2], 30.0f);

    EXPECT_TRUE(std::isfinite(normal[0]) && std::isfinite(normal[1]) && std::isfinite(normal[2]))
        << "Zero-area triangle produced non-finite normal ("
        << normal[0] << ", " << normal[1] << ", " << normal[2] << ")";
    EXPECT_TRUE(std::isfinite(d)) << "Zero-area triangle produced non-finite plane d=" << d;
    const float len = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    EXPECT_GT(len, 0.99f) << "Fallback normal is not unit length (" << len << ")";

    pReset();
}

TEST(LightMapperX64Test, CreateTriOnlyAndApplyUVDataInvalidBaseStageDoesNotOverwriteVertexX) {
    LightMapperFixture fx;
    ASSERT_TRUE(fx.Load());

    auto pStart = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMStart@@YAXXZ"));
    auto pReset = reinterpret_cast<void (*)()>(GetProcAddress(fx.hLM, "?LMReset@@YAXXZ"));
    auto pAddLM = reinterpret_cast<void (*)(int, sObject*, int, int, int, int)>(
        GetProcAddress(fx.hLM, "?LMAddLightMapObject@@YAXHPEAUsObject@@HHHH@Z"));
    auto pSetBaseStage = reinterpret_cast<void (*)(void*, int)>(
        GetProcAddress(fx.hLM, "?SetBaseStage@LMObject@@QEAAXH@Z"));
    auto pGroupPolys = reinterpret_cast<void (*)(void*, float)>(
        GetProcAddress(fx.hLM, "?GroupPolys@LMObject@@QEAAXM@Z"));
    auto pCreateTri = reinterpret_cast<void (*)(void*)>(
        GetProcAddress(fx.hLM, "?CreateTriOnlyAndApplyUVData@LMObject@@QEAAXXZ"));
    auto ppObjList = reinterpret_cast<void**>(
        GetProcAddress(fx.hLM, "?pLMObjectList@@3PEAVLMObject@@EA"));
    ASSERT_NE(pStart, nullptr);
    ASSERT_NE(pReset, nullptr);
    ASSERT_NE(pAddLM, nullptr);
    ASSERT_NE(pSetBaseStage, nullptr);
    ASSERT_NE(pGroupPolys, nullptr);
    ASSERT_NE(pCreateTri, nullptr);
    ASSERT_NE(ppObjList, nullptr);

    // Heap-allocate vertex/index buffers matching DBProBasic3DDebug CRT (/MD).
    auto* verts = new SyntheticTex2Vertex[3]{
        {123.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.1f, 0.2f, 0.3f, 0.4f},
        {456.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.5f, 0.6f, 0.7f, 0.8f},
        {789.0f, 40.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.9f, 0.1f, 0.2f, 0.9f},
    };
    auto* indices = new WORD[3]{0, 1, 2};

    std::vector<uint8_t> meshBuf(sizeof(sMesh), 0);
    std::vector<uint8_t> frameBuf(sizeof(sFrame), 0);
    std::vector<uint8_t> objBuf(sizeof(sObject), 0);
    sMesh& m = *reinterpret_cast<sMesh*>(meshBuf.data());
    m.pVertexData = reinterpret_cast<BYTE*>(verts);
    m.pIndices = indices;
    m.dwFVF = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX2;
    m.dwFVFOriginal = m.dwFVF;
    m.dwFVFSize = sizeof(SyntheticTex2Vertex);
    m.dwVertexCount = 3;
    m.dwIndexCount = 3;
    m.iPrimitiveType = D3DPT_TRIANGLELIST;
    m.dwTextureCount = 2;

    sFrame& fr = *reinterpret_cast<sFrame*>(frameBuf.data());
    fr.pMesh = &m;
    fr.matOriginal._11 = fr.matOriginal._22 = fr.matOriginal._33 = fr.matOriginal._44 = 1.0f;
    fr.matCombined = fr.matOriginal;
    fr.matAbsoluteWorld = fr.matOriginal;
    fr.matTransformed = fr.matOriginal;
    sFrame* framePtrs[1] = {&fr};
    sMesh* meshPtrs[1] = {&m};

    sObject& obj = *reinterpret_cast<sObject*>(objBuf.data());
    obj.iFrameCount = 1;
    obj.iMeshCount = 1;
    obj.ppFrameList = framePtrs;
    obj.ppMeshList = meshPtrs;
    obj.pFrame = &fr;
    obj.position.matWorld = fr.matOriginal;
    obj.position.vecScale.x = obj.position.vecScale.y = obj.position.vecScale.z = 1.0f;

    pStart();
    // SetBaseStage(-1) (also hit via LightMapper.cpp:512/539 when a mesh lacks
    // stage iBaseStage) triggers dwTU[-1] / dwTV[-1] OOB write (overwrites vertex X!).
    pAddLM(70000, &obj, 0, 0, 0, 0);
    ASSERT_NE(*ppObjList, nullptr);
    pSetBaseStage(*ppObjList, -1);
    pGroupPolys(*ppObjList, 1.0f);
    const DWORD exc = CallCreateTriOnlyWithSeh(pCreateTri, *ppObjList);
    EXPECT_EQ(exc, 0u) << "CreateTriOnlyAndApplyUVData faulted with 0x" << std::hex << exc;
    ASSERT_NE(m.pVertexData, nullptr);
    const auto* outVerts = reinterpret_cast<const SyntheticTex2Vertex*>(m.pVertexData);
    EXPECT_FLOAT_EQ(outVerts[0].x, 123.0f)
        << "Invalid iBaseStage=-1 corrupted vertex[0].x via dwTU[-1]/dwTV[-1]";
    EXPECT_FLOAT_EQ(outVerts[1].x, 456.0f)
        << "Invalid iBaseStage=-1 corrupted vertex[1].x via dwTU[-1]/dwTV[-1]";

    pReset();
    delete[] m.pVertexData;
    delete[] m.pIndices;
}

TEST(LightMapperX64Test, LMTextureNewHandlesHeapAllocFailureWithoutCrash) {
    LightMapperFixture fx;
    ASSERT_TRUE(fx.Load());

    auto ppLMHeap = reinterpret_cast<HANDLE*>(GetProcAddress(fx.hLM, "?g_hLMHeap@@3PEAXEA"));
    auto pNew = reinterpret_cast<void (*)(void*, int, int)>(
        GetProcAddress(fx.hLM, "?New@LMTexture@@QEAAXHH@Z"));
    auto pFree = reinterpret_cast<void (*)(void*)>(
        GetProcAddress(fx.hLM, "?Free@LMTexture@@QEAAXXZ"));
    auto pSetLumel = reinterpret_cast<void (*)(void*, int, int, float, float, float)>(
        GetProcAddress(fx.hLM, "?SetLumel@LMTexture@@QEAAXHHMMM@Z"));
    ASSERT_NE(ppLMHeap, nullptr);
    ASSERT_NE(pNew, nullptr);
    ASSERT_NE(pFree, nullptr);
    ASSERT_NE(pSetLumel, nullptr);

    // Swap in a fixed 4 KB heap so HeapAlloc for 600 pointer slots returns NULL.
    HANDLE tinyHeap = HeapCreate(0, 4096, 4096);
    ASSERT_NE(tinyHeap, nullptr);
    HANDLE savedHeap = *ppLMHeap;
    *ppLMHeap = tinyHeap;

    alignas(8) uint8_t texBuf[512] = {};
    const DWORD exc = CallLMTextureNewWithSeh(pNew, texBuf, 600, 600);
    if (exc == 0u) {
        pSetLumel(texBuf, 0, 0, 1.0f, 1.0f, 1.0f);
        pFree(texBuf);
    }

    *ppLMHeap = savedHeap;
    HeapDestroy(tinyHeap);

    EXPECT_EQ(exc, 0u) << "LMTexture::New dereferenced NULL HeapAlloc (exception 0x" << std::hex << exc << ")";
}
