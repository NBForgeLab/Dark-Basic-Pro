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
#include <cstdint>
#include <cstdlib>
#include <cstring>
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
