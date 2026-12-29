// test_sound_xaudio2.cpp
// Comprehensive correctness, ABI, edge-case, and throughput tests for
// DBProSoundDebug.dll (baseline DirectSound vs XAudio2 replacement).
//
// Set DBP_SOUND_DLL_PATH to target a specific DBProSoundDebug.dll; otherwise
// loads plugins/DBProSoundDebug.dll or DBProSoundDebug.dll.

#include <gtest/gtest.h>
#include <windows.h>
#include <mmreg.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "DbpPluginAbi.h"
#include "cruntimeerrors.h"
#include "globstruct.h"

namespace fs = std::filesystem;

namespace {

static void NoopUpdateFilename(LPSTR) {}
static void NoopDecrypt(LPSTR) {}
static void NoopEncrypt(LPSTR) {}
static void TestCreateDeleteString(DWORD_PTR* pdwPtr, DWORD dwSize) {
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

static float DwordBitsToFloat(DWORD bits) {
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

static void AppendBytes(std::vector<uint8_t>& out, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    out.insert(out.end(), p, p + n);
}

static void AppendFourCC(std::vector<uint8_t>& out, const char tag[4]) {
    AppendBytes(out, tag, 4);
}

static void AppendU32(std::vector<uint8_t>& out, uint32_t v) {
    AppendBytes(out, &v, 4);
}

static void AppendU16(std::vector<uint8_t>& out, uint16_t v) {
    AppendBytes(out, &v, 2);
}

static bool WriteFileBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return ofs.good();
}

static std::vector<uint8_t> MakePcmWav(uint16_t channels,
                                       uint32_t sampleRate,
                                       uint16_t bitsPerSample,
                                       uint32_t numFrames,
                                       double freqHz = 440.0) {
    const uint16_t blockAlign = static_cast<uint16_t>(channels * (bitsPerSample / 8));
    const uint32_t byteRate = sampleRate * blockAlign;
    const uint32_t dataSize = numFrames * blockAlign;

    std::vector<uint8_t> wav;
    wav.reserve(44 + dataSize);
    AppendFourCC(wav, "RIFF");
    AppendU32(wav, 36 + dataSize);
    AppendFourCC(wav, "WAVE");
    AppendFourCC(wav, "fmt ");
    AppendU32(wav, 16);
    AppendU16(wav, WAVE_FORMAT_PCM);
    AppendU16(wav, channels);
    AppendU32(wav, sampleRate);
    AppendU32(wav, byteRate);
    AppendU16(wav, blockAlign);
    AppendU16(wav, bitsPerSample);
    AppendFourCC(wav, "data");
    AppendU32(wav, dataSize);

    constexpr double kTwoPi = 6.28318530717958647692;
    for (uint32_t i = 0; i < numFrames; ++i) {
        const double s = std::sin(kTwoPi * freqHz * static_cast<double>(i) /
                                  static_cast<double>(sampleRate));
        for (uint16_t ch = 0; ch < channels; ++ch) {
            if (bitsPerSample == 8) {
                const uint8_t sample = static_cast<uint8_t>(
                    std::clamp(128.0 + s * 60.0, 0.0, 255.0));
                wav.push_back(sample);
            } else {
                const int16_t sample = static_cast<int16_t>(
                    std::clamp(s * 12000.0, -32767.0, 32767.0));
                AppendU16(wav, static_cast<uint16_t>(sample));
            }
        }
    }
    return wav;
}

static std::vector<uint8_t> MakeIeeeFloatWav(uint16_t channels,
                                             uint32_t sampleRate,
                                             uint32_t numFrames,
                                             double freqHz = 440.0) {
    const uint16_t blockAlign = static_cast<uint16_t>(channels * 4);
    const uint32_t byteRate = sampleRate * blockAlign;
    const uint32_t dataSize = numFrames * blockAlign;

    std::vector<uint8_t> wav;
    wav.reserve(44 + dataSize);
    AppendFourCC(wav, "RIFF");
    AppendU32(wav, 36 + dataSize);
    AppendFourCC(wav, "WAVE");
    AppendFourCC(wav, "fmt ");
    AppendU32(wav, 16);
    AppendU16(wav, WAVE_FORMAT_IEEE_FLOAT);
    AppendU16(wav, channels);
    AppendU32(wav, sampleRate);
    AppendU32(wav, byteRate);
    AppendU16(wav, blockAlign);
    AppendU16(wav, 32);
    AppendFourCC(wav, "data");
    AppendU32(wav, dataSize);

    constexpr double kTwoPi = 6.28318530717958647692;
    for (uint32_t i = 0; i < numFrames; ++i) {
        const float s = static_cast<float>(
            0.25 * std::sin(kTwoPi * freqHz * static_cast<double>(i) /
                            static_cast<double>(sampleRate)));
        for (uint16_t ch = 0; ch < channels; ++ch) {
            AppendBytes(wav, &s, sizeof(float));
        }
    }
    return wav;
}

// Synthesizes a minimal valid Microsoft ADPCM (tag 2) mono 22050 Hz WAV file
// containing silent blocks so ACM decompression path is exercised without any
// external fixture file.
static std::vector<uint8_t> MakeMsAdpcmWav(uint32_t numBlocks = 8) {
    constexpr uint16_t kChannels = 1;
    constexpr uint32_t kSampleRate = 22050;
    constexpr uint16_t kBlockAlign = 256;
    constexpr uint16_t kSamplesPerBlock = 500;
    constexpr uint16_t kNumCoef = 7;
    static constexpr int16_t kCoefs[kNumCoef][2] = {
        {256, 0}, {512, -256}, {0, 0}, {192, 64},
        {240, 0}, {460, -208}, {392, -232}
    };
    const uint32_t dataSize = numBlocks * kBlockAlign;
    const uint32_t fmtSize = 18 + 32; // WAVEFORMATEX(18) + MS ADPCM extra(32)
    const uint32_t totalSamples = numBlocks * kSamplesPerBlock;
    const uint32_t avgBytes =
        static_cast<uint32_t>((static_cast<double>(kSampleRate) * kBlockAlign) / kSamplesPerBlock);

    std::vector<uint8_t> wav;
    AppendFourCC(wav, "RIFF");
    AppendU32(wav, 4 + (8 + fmtSize) + (8 + 4) + (8 + dataSize));
    AppendFourCC(wav, "WAVE");
    AppendFourCC(wav, "fmt ");
    AppendU32(wav, fmtSize);
    AppendU16(wav, WAVE_FORMAT_ADPCM);
    AppendU16(wav, kChannels);
    AppendU32(wav, kSampleRate);
    AppendU32(wav, avgBytes);
    AppendU16(wav, kBlockAlign);
    AppendU16(wav, 4);
    AppendU16(wav, 32); // cbSize
    AppendU16(wav, kSamplesPerBlock);
    AppendU16(wav, kNumCoef);
    for (int i = 0; i < kNumCoef; ++i) {
        AppendU16(wav, static_cast<uint16_t>(kCoefs[i][0]));
        AppendU16(wav, static_cast<uint16_t>(kCoefs[i][1]));
    }
    AppendFourCC(wav, "fact");
    AppendU32(wav, 4);
    AppendU32(wav, totalSamples);
    AppendFourCC(wav, "data");
    AppendU32(wav, dataSize);
    const size_t dataOffset = wav.size();
    wav.resize(dataOffset + dataSize, 0);
    for (uint32_t b = 0; b < numBlocks; ++b) {
        uint8_t* blk = wav.data() + dataOffset + b * kBlockAlign;
        blk[0] = 0;  // bPredictor
        blk[1] = 16; // iDelta lo
        blk[2] = 0;  // iDelta hi
    }
    return wav;
}

class SoundPluginFixture : public ::testing::Test {
protected:
    using PFN_Constructor = void (*)(HWND);
    using PFN_Destructor = void (*)();
    using PFN_SetErrorHandler = void (*)(LPVOID);
    using PFN_PassCoreData = void (*)(LPVOID);
    using PFN_Update = void (*)();
    using PFN_GetSound = void* (*)(int);
    using PFN_GetSoundInterface = void* (*)();
    using PFN_GetSoundBuffer = void* (*)(int);

    using PFN_LoadSound1 = void (*)(LPSTR, int);
    using PFN_LoadSound2 = void (*)(LPSTR, int, int);
    using PFN_LoadSound3 = void (*)(LPSTR, int, int, int);
    using PFN_LoadSound4 = void (*)(LPSTR, int, int, int, int);
    using PFN_Load3DSound1 = void (*)(LPSTR, int);
    using PFN_Load3DSound2 = void (*)(LPSTR, int, int);
    using PFN_Load3DSound3 = void (*)(LPSTR, int, int, int);
    using PFN_CloneSound = void (*)(int, int);
    using PFN_DeleteSound = void (*)(int);

    using PFN_PlaySound = void (*)(int);
    using PFN_PlaySoundOffset = void (*)(int, int);
    using PFN_LoopSound1 = void (*)(int);
    using PFN_LoopSound2 = void (*)(int, int);
    using PFN_LoopSound3 = void (*)(int, int, int);
    using PFN_LoopSound4 = void (*)(int, int, int, int);
    using PFN_StopSound = void (*)(int);
    using PFN_PauseSound = void (*)(int);
    using PFN_ResumeSound = void (*)(int);

    using PFN_SetSoundInt = void (*)(int, int);
    using PFN_GetSoundInt = int (*)(int);
    using PFN_GetSoundDword = DWORD (*)(int);
    using PFN_PositionSound = void (*)(int, float, float, float);
    using PFN_ListenerVec3 = void (*)(float, float, float);
    using PFN_ScaleListener = void (*)(float);
    using PFN_GetListenerDword = DWORD (*)();
    using PFN_SetEAX = void (*)(int);
    using PFN_SaveSound = void (*)(LPSTR, int);
    using PFN_StopRecordingSound = void (*)();

    using PFN_GetSoundData = void (*)(int, DWORD*, DWORD*, DWORD*, LPSTR*, DWORD*, bool, WAVEFORMATEX*);
    using PFN_SetSoundData = void (*)(int, DWORD, DWORD, DWORD, LPSTR, DWORD, WAVEFORMATEX);

    using PFN_DbpGetPluginDescriptor = const DbpPluginDescriptor* (*)();
    using PFN_DbpInitializePlugin = DbpStatus (*)(const DbpHostServices*);
    using PFN_DbpShutdownPlugin = void (*)();

    HMODULE hMod = nullptr;
    HWND hWnd = nullptr;
    CRuntimeErrorHandler errHandler{0};
    GlobStruct glob{};
    fs::path tempDir;
    bool isXAudio2Backend = false;

    PFN_Constructor pConstructor = nullptr;
    PFN_Destructor pDestructor = nullptr;
    PFN_SetErrorHandler pSetErrorHandler = nullptr;
    PFN_PassCoreData pPassCoreData = nullptr;
    PFN_Update pUpdate = nullptr;
    PFN_GetSound pGetSound = nullptr;
    PFN_GetSoundInterface pGetSoundInterface = nullptr;
    PFN_GetSoundBuffer pGetSoundBuffer = nullptr;

    PFN_LoadSound1 pLoadSound1 = nullptr;
    PFN_LoadSound2 pLoadSound2 = nullptr;
    PFN_LoadSound3 pLoadSound3 = nullptr;
    PFN_LoadSound4 pLoadSound4 = nullptr;
    PFN_Load3DSound1 pLoad3DSound1 = nullptr;
    PFN_Load3DSound2 pLoad3DSound2 = nullptr;
    PFN_Load3DSound3 pLoad3DSound3 = nullptr;
    PFN_CloneSound pCloneSound = nullptr;
    PFN_DeleteSound pDeleteSound = nullptr;

    PFN_PlaySound pPlaySound = nullptr;
    PFN_PlaySoundOffset pPlaySoundOffset = nullptr;
    PFN_LoopSound1 pLoopSound1 = nullptr;
    PFN_LoopSound2 pLoopSound2 = nullptr;
    PFN_LoopSound3 pLoopSound3 = nullptr;
    PFN_LoopSound4 pLoopSound4 = nullptr;
    PFN_StopSound pStopSound = nullptr;
    PFN_PauseSound pPauseSound = nullptr;
    PFN_ResumeSound pResumeSound = nullptr;

    PFN_SetSoundInt pSetSoundVolume = nullptr;
    PFN_SetSoundInt pSetSoundVolumeEx = nullptr;
    PFN_SetSoundInt pSetSoundPan = nullptr;
    PFN_SetSoundInt pSetSoundSpeed = nullptr;
    PFN_GetSoundInt pGetSoundExist = nullptr;
    PFN_GetSoundInt pGetSoundType = nullptr;
    PFN_GetSoundInt pGetSoundPlaying = nullptr;
    PFN_GetSoundInt pGetSoundLooping = nullptr;
    PFN_GetSoundInt pGetSoundPaused = nullptr;
    PFN_GetSoundInt pGetSoundPan = nullptr;
    PFN_GetSoundInt pGetSoundSpeed = nullptr;
    PFN_GetSoundInt pGetSoundVolume = nullptr;

    PFN_PositionSound pPositionSound = nullptr;
    PFN_ListenerVec3 pPositionListener = nullptr;
    PFN_ListenerVec3 pRotateListener = nullptr;
    PFN_ScaleListener pScaleListener = nullptr;
    PFN_GetSoundDword pGetSoundPosX = nullptr;
    PFN_GetSoundDword pGetSoundPosY = nullptr;
    PFN_GetSoundDword pGetSoundPosZ = nullptr;
    PFN_GetListenerDword pGetListenerPosX = nullptr;
    PFN_GetListenerDword pGetListenerPosY = nullptr;
    PFN_GetListenerDword pGetListenerPosZ = nullptr;
    PFN_GetListenerDword pGetListenerAngX = nullptr;
    PFN_GetListenerDword pGetListenerAngY = nullptr;
    PFN_GetListenerDword pGetListenerAngZ = nullptr;
    PFN_SetEAX pSetEAX = nullptr;
    PFN_SaveSound pSaveSound = nullptr;
    PFN_StopRecordingSound pStopRecordingSound = nullptr;

    PFN_GetSoundData pGetSoundData = nullptr;
    PFN_SetSoundData pSetSoundData = nullptr;

    PFN_DbpGetPluginDescriptor pGetDescriptor = nullptr;
    PFN_DbpInitializePlugin pInitPlugin = nullptr;
    PFN_DbpShutdownPlugin pShutdownPlugin = nullptr;

    void ClearError() { errHandler.dwErrorCode = 0; }

    void SetUp() override {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        tempDir = fs::temp_directory_path() /
                  ("dbp_sound_test_" + std::to_string(GetCurrentProcessId()) + "_" +
                   std::to_string(stamp));
        fs::create_directories(tempDir);

        char envPath[MAX_PATH] = {};
        const DWORD envLen = GetEnvironmentVariableA("DBP_SOUND_DLL_PATH", envPath, MAX_PATH);
        if (envLen > 0 && envLen < MAX_PATH) {
            hMod = LoadLibraryA(envPath);
        } else {
            hMod = LoadLibraryA("plugins/DBProSoundDebug.dll");
            if (!hMod) {
                hMod = LoadLibraryA("DBProSoundDebug.dll");
            }
        }
        ASSERT_NE(hMod, nullptr) << "Failed to load DBProSoundDebug.dll";

        auto load = [this](const char* name) -> FARPROC {
            return GetProcAddress(hMod, name);
        };

        pConstructor = reinterpret_cast<PFN_Constructor>(load("?Constructor@@YAXPEAUHWND__@@@Z"));
        pDestructor = reinterpret_cast<PFN_Destructor>(load("?Destructor@@YAXXZ"));
        pSetErrorHandler = reinterpret_cast<PFN_SetErrorHandler>(load("?SetErrorHandler@@YAXPEAX@Z"));
        pPassCoreData = reinterpret_cast<PFN_PassCoreData>(load("?PassCoreData@@YAXPEAX@Z"));
        pUpdate = reinterpret_cast<PFN_Update>(load("?Update@@YAXXZ"));
        pGetSound = reinterpret_cast<PFN_GetSound>(load("?GetSound@@YAPEAUsSoundData@@H@Z"));
        pGetSoundInterface = reinterpret_cast<PFN_GetSoundInterface>(load("?GetSoundInterface@@YAPEAUIDirectSound8@@XZ"));
        pGetSoundBuffer = reinterpret_cast<PFN_GetSoundBuffer>(load("?GetSoundBuffer@@YAPEAUIDirectSound3DBuffer@@H@Z"));

        pLoadSound1 = reinterpret_cast<PFN_LoadSound1>(load("?LoadSound@@YAXPEADH@Z"));
        pLoadSound2 = reinterpret_cast<PFN_LoadSound2>(load("?LoadSound@@YAXPEADHH@Z"));
        pLoadSound3 = reinterpret_cast<PFN_LoadSound3>(load("?LoadSound@@YAXPEADHHH@Z"));
        pLoadSound4 = reinterpret_cast<PFN_LoadSound4>(load("?LoadSound@@YAXPEADHHHH@Z"));
        pLoad3DSound1 = reinterpret_cast<PFN_Load3DSound1>(load("?Load3DSound@@YAXPEADH@Z"));
        pLoad3DSound2 = reinterpret_cast<PFN_Load3DSound2>(load("?Load3DSound@@YAXPEADHH@Z"));
        pLoad3DSound3 = reinterpret_cast<PFN_Load3DSound3>(load("?Load3DSound@@YAXPEADHHH@Z"));
        pCloneSound = reinterpret_cast<PFN_CloneSound>(load("?CloneSound@@YAXHH@Z"));
        pDeleteSound = reinterpret_cast<PFN_DeleteSound>(load("?DeleteSound@@YAXH@Z"));

        pPlaySound = reinterpret_cast<PFN_PlaySound>(load("?PlaySoundA@@YAXH@Z"));
        pPlaySoundOffset = reinterpret_cast<PFN_PlaySoundOffset>(load("?PlaySoundOffset@@YAXHH@Z"));
        pLoopSound1 = reinterpret_cast<PFN_LoopSound1>(load("?LoopSound@@YAXH@Z"));
        pLoopSound2 = reinterpret_cast<PFN_LoopSound2>(load("?LoopSound@@YAXHH@Z"));
        pLoopSound3 = reinterpret_cast<PFN_LoopSound3>(load("?LoopSound@@YAXHHH@Z"));
        pLoopSound4 = reinterpret_cast<PFN_LoopSound4>(load("?LoopSound@@YAXHHHH@Z"));
        pStopSound = reinterpret_cast<PFN_StopSound>(load("?StopSound@@YAXH@Z"));
        pPauseSound = reinterpret_cast<PFN_PauseSound>(load("?PauseSound@@YAXH@Z"));
        pResumeSound = reinterpret_cast<PFN_ResumeSound>(load("?ResumeSound@@YAXH@Z"));

        pSetSoundVolume = reinterpret_cast<PFN_SetSoundInt>(load("?SetSoundVolume@@YAXHH@Z"));
        pSetSoundVolumeEx = reinterpret_cast<PFN_SetSoundInt>(load("?dbSetSoundVolumeEx@@YAXHH@Z"));
        pSetSoundPan = reinterpret_cast<PFN_SetSoundInt>(load("?SetSoundPan@@YAXHH@Z"));
        pSetSoundSpeed = reinterpret_cast<PFN_SetSoundInt>(load("?SetSoundSpeed@@YAXHH@Z"));
        pGetSoundExist = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundExist@@YAHH@Z"));
        pGetSoundType = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundType@@YAHH@Z"));
        pGetSoundPlaying = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundPlaying@@YAHH@Z"));
        pGetSoundLooping = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundLooping@@YAHH@Z"));
        pGetSoundPaused = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundPaused@@YAHH@Z"));
        pGetSoundPan = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundPan@@YAHH@Z"));
        pGetSoundSpeed = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundSpeed@@YAHH@Z"));
        pGetSoundVolume = reinterpret_cast<PFN_GetSoundInt>(load("?GetSoundVolume@@YAHH@Z"));

        pPositionSound = reinterpret_cast<PFN_PositionSound>(load("?PositionSound@@YAXHMMM@Z"));
        pPositionListener = reinterpret_cast<PFN_ListenerVec3>(load("?PositionListener@@YAXMMM@Z"));
        pRotateListener = reinterpret_cast<PFN_ListenerVec3>(load("?RotateListener@@YAXMMM@Z"));
        pScaleListener = reinterpret_cast<PFN_ScaleListener>(load("?ScaleListener@@YAXM@Z"));
        pGetSoundPosX = reinterpret_cast<PFN_GetSoundDword>(load("?GetSoundPositionXEx@@YAKH@Z"));
        pGetSoundPosY = reinterpret_cast<PFN_GetSoundDword>(load("?GetSoundPositionYEx@@YAKH@Z"));
        pGetSoundPosZ = reinterpret_cast<PFN_GetSoundDword>(load("?GetSoundPositionZEx@@YAKH@Z"));
        pGetListenerPosX = reinterpret_cast<PFN_GetListenerDword>(load("?GetListenerPositionXEx@@YAKXZ"));
        pGetListenerPosY = reinterpret_cast<PFN_GetListenerDword>(load("?GetListenerPositionYEx@@YAKXZ"));
        pGetListenerPosZ = reinterpret_cast<PFN_GetListenerDword>(load("?GetListenerPositionZEx@@YAKXZ"));
        pGetListenerAngX = reinterpret_cast<PFN_GetListenerDword>(load("?GetListenerAngleXEx@@YAKXZ"));
        pGetListenerAngY = reinterpret_cast<PFN_GetListenerDword>(load("?GetListenerAngleYEx@@YAKXZ"));
        pGetListenerAngZ = reinterpret_cast<PFN_GetListenerDword>(load("?GetListenerAngleZEx@@YAKXZ"));
        pSetEAX = reinterpret_cast<PFN_SetEAX>(load("?SetEAX@@YAXH@Z"));
        pSaveSound = reinterpret_cast<PFN_SaveSound>(load("?SaveSound@@YAXPEADH@Z"));
        pStopRecordingSound = reinterpret_cast<PFN_StopRecordingSound>(load("?StopRecordingSound@@YAXXZ"));

        pGetSoundData = reinterpret_cast<PFN_GetSoundData>(
            load("?GetSoundData@@YAXHPEAK00PEAPEAD0_NPEAUtWAVEFORMATEX@@@Z"));
        pSetSoundData = reinterpret_cast<PFN_SetSoundData>(
            load("?SetSoundData@@YAXHKKKPEADKUtWAVEFORMATEX@@@Z"));

        pGetDescriptor = reinterpret_cast<PFN_DbpGetPluginDescriptor>(load("Dbp_GetPluginDescriptor"));
        pInitPlugin = reinterpret_cast<PFN_DbpInitializePlugin>(load("Dbp_InitializePlugin"));
        pShutdownPlugin = reinterpret_cast<PFN_DbpShutdownPlugin>(load("Dbp_ShutdownPlugin"));

        ASSERT_NE(pConstructor, nullptr);
        ASSERT_NE(pDestructor, nullptr);
        ASSERT_NE(pSetErrorHandler, nullptr);
        ASSERT_NE(pPassCoreData, nullptr);
        ASSERT_NE(pLoadSound1, nullptr);
        ASSERT_NE(pLoad3DSound1, nullptr);
        ASSERT_NE(pGetSoundData, nullptr);
        ASSERT_NE(pSetSoundData, nullptr);
        ASSERT_NE(pGetDescriptor, nullptr);

        // Hidden window so DirectSound SetCooperativeLevel(DSSCL_PRIORITY) works.
        hWnd = CreateWindowA("STATIC", "DBPSoundTest", WS_OVERLAPPED,
                             0, 0, 16, 16, nullptr, nullptr,
                             GetModuleHandleA(nullptr), nullptr);
        ASSERT_NE(hWnd, nullptr);

        // Guard against DBProCore Encrypt() ever touching test files.
        std::memset(&glob, 0, sizeof(glob));
        glob.CreateDeleteString = &TestCreateDeleteString;
        glob.UpdateFilenameFromVirtualTable = &NoopUpdateFilename;
        glob.Decrypt = &NoopDecrypt;
        glob.Encrypt = &NoopEncrypt;
        glob.hWnd = hWnd;
        strncpy_s(glob.pEXEUnpackDirectory,
                  "Z:\\__dbp_nonexistent_unpack_sentinel__", _TRUNCATE);

        errHandler.dwErrorCode = 0;
        pSetErrorHandler(&errHandler);
        pPassCoreData(&glob);
        pConstructor(hWnd);

        isXAudio2Backend = (pGetSoundInterface && pGetSoundInterface() == nullptr);
    }

    void TearDown() override {
        if (pDestructor) {
            pDestructor();
        }
        if (hWnd) {
            DestroyWindow(hWnd);
            hWnd = nullptr;
        }
        if (hMod) {
            FreeLibrary(hMod);
            hMod = nullptr;
        }
        std::error_code ec;
        if (!tempDir.empty()) {
            fs::remove_all(tempDir, ec);
        }
    }

    fs::path WriteTempWav(const std::string& name, const std::vector<uint8_t>& bytes) {
        fs::path p = tempDir / name;
        EXPECT_TRUE(WriteFileBytes(p, bytes)) << "Failed to write " << p;
        return p;
    }

    fs::path CopyRealAsset(const fs::path& src, const std::string& dstName) {
        if (!fs::exists(src)) return {};
        fs::path dst = tempDir / dstName;
        std::error_code ec;
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
        return ec ? fs::path{} : dst;
    }

    static fs::path FpscAudioRoot() {
        return fs::path(DBP_TEST_SOURCE_ROOT).parent_path() /
               "FPS-Creator-Classic" / "FPS Creator Editor" / "Files" / "audiobank";
    }
};

TEST_F(SoundPluginFixture, ExportsV1DescriptorAndLegacySymbols) {
    ASSERT_NE(pGetDescriptor, nullptr);
    ASSERT_NE(pInitPlugin, nullptr);
    ASSERT_NE(pShutdownPlugin, nullptr);
    ASSERT_NE(pGetSound, nullptr);
    ASSERT_NE(pGetSoundInterface, nullptr);
    ASSERT_NE(pGetSoundBuffer, nullptr);
    ASSERT_NE(pGetSoundData, nullptr);
    ASSERT_NE(pSetSoundData, nullptr);
    ASSERT_NE(pLoadSound1, nullptr);
    ASSERT_NE(pLoadSound2, nullptr);
    ASSERT_NE(pLoadSound3, nullptr);
    ASSERT_NE(pLoadSound4, nullptr);
    ASSERT_NE(pLoad3DSound1, nullptr);
    ASSERT_NE(pLoad3DSound2, nullptr);
    ASSERT_NE(pLoad3DSound3, nullptr);
    ASSERT_NE(pSetSoundVolumeEx, nullptr);

    const DbpPluginDescriptor* desc = pGetDescriptor();
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(Dbp_ValidateDescriptor(desc), nullptr);
    EXPECT_STREQ(desc->pluginName, "Sound");
    EXPECT_EQ(desc->commandCount, 47u);

    std::printf("[BACKEND] %s\n", isXAudio2Backend ? "XAudio2" : "DirectSound");
}

TEST_F(SoundPluginFixture, LoadsPcmFloatAdpcmAndOggFormats) {
    const auto p8m = WriteTempWav("pcm8m.wav", MakePcmWav(1, 22050, 8, 4410));
    const auto p16m = WriteTempWav("pcm16m.wav", MakePcmWav(1, 22050, 16, 4410));
    const auto p16s = WriteTempWav("pcm16s.wav", MakePcmWav(2, 44100, 16, 8820));
    const auto pf32 = WriteTempWav("float32s.wav", MakeIeeeFloatWav(2, 44100, 4410));
    const auto adpcm = WriteTempWav("msadpcm.wav", MakeMsAdpcmWav(6));

    std::string s1 = p8m.string();
    std::string s2 = p16m.string();
    std::string s3 = p16s.string();
    std::string s4 = pf32.string();
    std::string s5 = adpcm.string();

    ClearError();
    pLoadSound3(s1.data(), 1, 0, 1);
    EXPECT_EQ(pGetSoundExist(1), 1);
    EXPECT_EQ(pGetSoundType(1), 0);

    ClearError();
    pLoad3DSound2(s2.data(), 2, 1);
    EXPECT_EQ(pGetSoundExist(2), 1);
    EXPECT_EQ(pGetSoundType(2), 1);

    ClearError();
    pLoadSound3(s3.data(), 3, 0, 1);
    EXPECT_EQ(pGetSoundExist(3), 1);

    // Stereo WAV loaded as 3D: DirectSound rejects nChannels > 1; XAudio2 supports it.
    ClearError();
    pLoad3DSound2(s3.data(), 4, 1);
    if (isXAudio2Backend) {
        EXPECT_EQ(pGetSoundExist(4), 1);
        EXPECT_EQ(pGetSoundType(4), 1);
        pPositionSound(4, 100.0f, 50.0f, -200.0f);
        EXPECT_NEAR(DwordBitsToFloat(pGetSoundPosX(4)), 100.0f, 1e-3f);
    } else {
        std::printf("[BASELINE] Load3DSound(stereo) exist=%d\n", pGetSoundExist(4));
    }

    ClearError();
    pLoadSound3(s4.data(), 5, 0, 1);
    if (isXAudio2Backend) {
        EXPECT_EQ(pGetSoundExist(5), 1);
    } else {
        std::printf("[BASELINE] LoadSound(float32) exist=%d\n", pGetSoundExist(5));
    }

    ClearError();
    pLoadSound3(s5.data(), 6, 0, 1);
    std::printf("[FORMAT] LoadSound(msadpcm) exist=%d\n", pGetSoundExist(6));
    if (isXAudio2Backend) {
        EXPECT_EQ(pGetSoundExist(6), 1);
    }

    // Copy real mono OGG Vorbis (never touch repo asset in place).
    const auto oggPath = CopyRealAsset(
        FpscAudioRoot() / "voices" / "male" / "hurt1.ogg", "hurt1.ogg");
    if (!oggPath.empty()) {
        std::string so = oggPath.string();
        ClearError();
        pLoadSound3(so.data(), 7, 0, 0);
        EXPECT_EQ(pGetSoundExist(7), 1);
        EXPECT_EQ(errHandler.dwErrorCode, 0u);
        pPlaySound(7);
        EXPECT_EQ(pGetSoundPlaying(7), 1);
        pStopSound(7);
        EXPECT_EQ(pGetSoundPlaying(7), 0);

        // Also test 3D OGG load and exact PCM byte size via GetSoundData on XAudio2.
        ClearError();
        pLoad3DSound2(so.data(), 8, 0);
        EXPECT_EQ(pGetSoundExist(8), 1);
        if (isXAudio2Backend) {
            DWORD bps = 0, freq = 0, dur = 0, sz = 0;
            LPSTR data = nullptr;
            WAVEFORMATEX wfx{};
            pGetSoundData(7, &bps, &freq, &dur, &data, &sz, true, &wfx);
            ASSERT_NE(data, nullptr);
            EXPECT_EQ(wfx.nChannels, 1);
            EXPECT_EQ(wfx.wBitsPerSample, 16);
            EXPECT_EQ(wfx.nSamplesPerSec, 22050u);
            EXPECT_GT(sz, 0u);
            EXPECT_EQ(sz % wfx.nBlockAlign, 0u);
            pGetSoundData(0, nullptr, nullptr, nullptr, &data, nullptr, false, nullptr);
        }
    } else {
        std::printf("[SKIP] hurt1.ogg not found under FPSC audiobank\n");
    }
}

TEST_F(SoundPluginFixture, ErrorPathsAndInvalidIds) {
    const auto valid = WriteTempWav("valid.wav", MakePcmWav(1, 22050, 16, 2205));
    const auto corrupt = WriteTempWav("corrupt.wav", {'N', 'O', 'T', 'A', 'W', 'A', 'V', '!'});
    const auto empty = WriteTempWav("empty.wav", {});
    const auto missing = tempDir / "does_not_exist.wav";

    std::string sMissing = missing.string();
    std::string sCorrupt = corrupt.string();
    std::string sEmpty = empty.string();
    std::string sValid = valid.string();

    // Missing with silent fail = 1 must not report error.
    ClearError();
    pLoadSound3(sMissing.data(), 1, 0, 1);
    EXPECT_EQ(pGetSoundExist(1), 0);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    // Missing with silent fail = 0 must report RUNTIMEERROR_SOUNDLOADFAILED.
    ClearError();
    pLoadSound3(sMissing.data(), 1, 0, 0);
    EXPECT_EQ(pGetSoundExist(1), 0);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDLOADFAILED));

    // Corrupt & empty files.
    ClearError();
    pLoadSound3(sCorrupt.data(), 2, 0, 1);
    EXPECT_EQ(pGetSoundExist(2), 0);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    ClearError();
    pLoadSound3(sEmpty.data(), 3, 0, 0);
    EXPECT_EQ(pGetSoundExist(3), 0);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDLOADFAILED));

    // Illegal IDs.
    ClearError();
    pLoadSound3(sValid.data(), 0, 0, 0);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDNUMBERILLEGAL));
    ClearError();
    pLoadSound3(sValid.data(), -5, 0, 0);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDNUMBERILLEGAL));
    ClearError();
    pGetSoundExist(0);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDNUMBERILLEGAL));

    // Valid load + duplicate load error.
    ClearError();
    pLoadSound1(sValid.data(), 10);
    EXPECT_EQ(pGetSoundExist(10), 1);
    ClearError();
    pLoadSound1(sValid.data(), 10);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDALREADYEXISTS));
    ClearError();
    pLoadSound3(sValid.data(), 10, 0, 1);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    // Nonexistent sound operations.
    ClearError();
    pPlaySound(99);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDNOTEXIST));
    ClearError();
    pDeleteSound(99);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDNOTEXIST));

    // SaveSound on non-recorded sound, StopRecordingSound no-op, SetEAX obsolete.
    auto outPath = (tempDir / "out.wav").string();
    ClearError();
    pSaveSound(outPath.data(), 10);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDSAVEFAILED));

    ClearError();
    pStopRecordingSound();
    EXPECT_EQ(errHandler.dwErrorCode, 0u);

    ClearError();
    pSetEAX(1);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_COMMANDNOWOBSOLETE));
}

TEST_F(SoundPluginFixture, PlaybackControlsPropertiesAndLooping) {
    // 0.25s 22050 Hz 16-bit mono WAV.
    const auto longWav = WriteTempWav("tone.wav", MakePcmWav(1, 22050, 16, 5512));
    // 0.05s short WAV to verify Update() clears playing flag on natural finish.
    const auto shortWav = WriteTempWav("short.wav", MakePcmWav(1, 22050, 16, 1102));

    std::string sLong = longWav.string();
    std::string sShort = shortWav.string();
    pLoadSound1(sLong.data(), 1);
    pLoadSound1(sShort.data(), 2);
    ASSERT_EQ(pGetSoundExist(1), 1);
    ASSERT_EQ(pGetSoundExist(2), 1);

    // Defaults.
    EXPECT_EQ(pGetSoundVolume(1), 100);
    EXPECT_EQ(pGetSoundPlaying(1), 0);
    EXPECT_EQ(pGetSoundLooping(1), 0);
    EXPECT_EQ(pGetSoundPaused(1), 0);
    EXPECT_EQ(pGetSoundSpeed(1), 22050);
    if (isXAudio2Backend) {
        EXPECT_EQ(pGetSoundPan(1), 0);
    } else {
        std::printf("[BASELINE] default GetSoundPan=%d\n", pGetSoundPan(1));
    }

    // Play / Pause / Resume / Stop.
    pPlaySound(1);
    EXPECT_EQ(pGetSoundPlaying(1), 1);
    EXPECT_EQ(pGetSoundPaused(1), 0);
    EXPECT_EQ(pGetSoundLooping(1), 0);

    pPauseSound(1);
    EXPECT_EQ(pGetSoundPaused(1), 1);

    pResumeSound(1);
    EXPECT_EQ(pGetSoundPaused(1), 0);
    EXPECT_EQ(pGetSoundPlaying(1), 1);

    pStopSound(1);
    EXPECT_EQ(pGetSoundPlaying(1), 0);
    EXPECT_EQ(pGetSoundPaused(1), 0);
    EXPECT_EQ(pGetSoundLooping(1), 0);

    // PlaySoundOffset.
    ClearError();
    pPlaySoundOffset(1, 2048);
    EXPECT_EQ(errHandler.dwErrorCode, 0u);
    EXPECT_EQ(pGetSoundPlaying(1), 1);
    pStopSound(1);

    // LoopSound 1/2/3/4 args.
    pLoopSound1(1);
    EXPECT_EQ(pGetSoundPlaying(1), 1);
    EXPECT_EQ(pGetSoundLooping(1), 1);
    pPauseSound(1);
    EXPECT_EQ(pGetSoundPaused(1), 1);
    pResumeSound(1);
    EXPECT_EQ(pGetSoundPaused(1), 0);
    EXPECT_EQ(pGetSoundLooping(1), 1);
    pStopSound(1);

    pLoopSound2(1, 512);
    EXPECT_EQ(pGetSoundLooping(1), 1);
    pStopSound(1);

    pLoopSound3(1, 512, 4096);
    EXPECT_EQ(pGetSoundLooping(1), 1);
    pStopSound(1);

    pLoopSound4(1, 512, 4096, 1024);
    EXPECT_EQ(pGetSoundLooping(1), 1);
    pStopSound(1);

    // Volume / Pan / Speed bounds + roundtrip.
    pSetSoundVolume(1, 42);
    EXPECT_EQ(pGetSoundVolume(1), 42);
    ClearError();
    pSetSoundVolume(1, 101);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDVOLUMEILLEGAL));
    ClearError();
    pSetSoundVolume(1, -1);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDVOLUMEILLEGAL));
    pSetSoundVolume(1, 0);
    EXPECT_EQ(pGetSoundVolume(1), 0);
    pSetSoundVolume(1, 100);
    EXPECT_EQ(pGetSoundVolume(1), 100);

    // dbSetSoundVolumeEx.
    pSetSoundVolumeEx(1, -1200);
    EXPECT_EQ(pGetSoundVolume(1), -1200);
    pSetSoundVolume(1, 80);
    EXPECT_EQ(pGetSoundVolume(1), 80);

    pSetSoundPan(1, -5000);
    EXPECT_EQ(pGetSoundPan(1), -5000);
    pSetSoundPan(1, 7500);
    EXPECT_EQ(pGetSoundPan(1), 7500);
    pSetSoundPan(1, 0);
    EXPECT_EQ(pGetSoundPan(1), 0);
    ClearError();
    pSetSoundPan(1, 10001);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDPANVALUEILLEGAL));
    ClearError();
    pSetSoundPan(1, -10001);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDPANVALUEILLEGAL));

    pSetSoundSpeed(1, 44100);
    EXPECT_EQ(pGetSoundSpeed(1), 44100);
    pSetSoundSpeed(1, 11025);
    EXPECT_EQ(pGetSoundSpeed(1), 11025);
    ClearError();
    pSetSoundSpeed(1, 99);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDFREQILLEGAL));
    ClearError();
    pSetSoundSpeed(1, 100001);
    EXPECT_EQ(errHandler.dwErrorCode, static_cast<uint32_t>(RUNTIMEERROR_SOUNDFREQILLEGAL));

    // Natural completion detected by Update().
    pPlaySound(2);
    EXPECT_EQ(pGetSoundPlaying(2), 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    pUpdate();
    EXPECT_EQ(pGetSoundPlaying(2), 0);
}

TEST_F(SoundPluginFixture, Spatial3DAndListenerState) {
    const auto mono = WriteTempWav("mono3d.wav", MakePcmWav(1, 22050, 16, 4410));
    std::string sMono = mono.string();
    pLoad3DSound1(sMono.data(), 1);
    ASSERT_EQ(pGetSoundExist(1), 1);
    EXPECT_EQ(pGetSoundType(1), 1);

    pPositionSound(1, 150.0f, 25.0f, -350.0f);
    EXPECT_NEAR(DwordBitsToFloat(pGetSoundPosX(1)), 150.0f, 1e-2f);
    EXPECT_NEAR(DwordBitsToFloat(pGetSoundPosY(1)), 25.0f, 1e-2f);
    EXPECT_NEAR(DwordBitsToFloat(pGetSoundPosZ(1)), -350.0f, 1e-2f);

    pPositionListener(10.0f, 20.0f, 30.0f);
    EXPECT_NEAR(DwordBitsToFloat(pGetListenerPosX()), 10.0f, 1e-2f);
    EXPECT_NEAR(DwordBitsToFloat(pGetListenerPosY()), 20.0f, 1e-2f);
    EXPECT_NEAR(DwordBitsToFloat(pGetListenerPosZ()), 30.0f, 1e-2f);

    pRotateListener(15.0f, 90.0f, -5.0f);
    EXPECT_NEAR(DwordBitsToFloat(pGetListenerAngX()), 15.0f, 1e-2f);
    EXPECT_NEAR(DwordBitsToFloat(pGetListenerAngY()), 90.0f, 1e-2f);
    EXPECT_NEAR(DwordBitsToFloat(pGetListenerAngZ()), -5.0f, 1e-2f);

    pScaleListener(2.5f);
    pPlaySound(1);
    pUpdate();
    pUpdate();
    EXPECT_EQ(pGetSoundPlaying(1), 1);
    pStopSound(1);
}

TEST_F(SoundPluginFixture, CloneSurvivesSourceDeletionAndDataRoundtrips) {
    const auto wav = WriteTempWav("clonesrc.wav", MakePcmWav(1, 22050, 16, 4410));
    std::string sWav = wav.string();
    pLoad3DSound1(sWav.data(), 1);
    ASSERT_EQ(pGetSoundExist(1), 1);

    pSetSoundVolume(1, 75);
    pPositionSound(1, 50.0f, 0.0f, 100.0f);
    pCloneSound(2, 1);
    ASSERT_EQ(pGetSoundExist(2), 1);
    EXPECT_EQ(pGetSoundType(2), 1);

    // Independent volume & position.
    pSetSoundVolume(2, 30);
    pPositionSound(2, -50.0f, 10.0f, 200.0f);
    EXPECT_EQ(pGetSoundVolume(1), 75);
    EXPECT_EQ(pGetSoundVolume(2), 30);
    EXPECT_NEAR(DwordBitsToFloat(pGetSoundPosX(1)), 50.0f, 1e-2f);
    EXPECT_NEAR(DwordBitsToFloat(pGetSoundPosX(2)), -50.0f, 1e-2f);

    // Delete source sound; clone must keep working cleanly.
    pDeleteSound(1);
    EXPECT_EQ(pGetSoundExist(1), 0);
    EXPECT_EQ(pGetSoundExist(2), 1);
    pPlaySound(2);
    EXPECT_EQ(pGetSoundPlaying(2), 1);
    pStopSound(2);

    // GetSoundData / SetSoundData roundtrip (exact memblocks contract).
    DWORD bps = 0, freq = 0, dur = 0, sz = 0;
    LPSTR pData = nullptr;
    WAVEFORMATEX wfx{};
    pGetSoundData(2, &bps, &freq, &dur, &pData, &sz, true, &wfx);
    ASSERT_NE(pData, nullptr);
    EXPECT_EQ(wfx.wFormatTag, WAVE_FORMAT_PCM);
    EXPECT_EQ(wfx.nChannels, 1);
    EXPECT_EQ(wfx.nSamplesPerSec, 22050u);
    EXPECT_EQ(wfx.wBitsPerSample, 16);
    EXPECT_EQ(sz, 4410u * 2u);

    pSetSoundData(3, bps, freq, dur, pData, sz, wfx);
    pGetSoundData(0, nullptr, nullptr, nullptr, &pData, nullptr, false, nullptr);
    EXPECT_EQ(pGetSoundExist(3), 1);
    EXPECT_EQ(pGetSoundSpeed(3), 22050);

    // Verify roundtripped bytes match.
    DWORD sz3 = 0;
    LPSTR pData3 = nullptr;
    WAVEFORMATEX wfx3{};
    pGetSoundData(3, &bps, &freq, &dur, &pData3, &sz3, true, &wfx3);
    ASSERT_NE(pData3, nullptr);
    EXPECT_EQ(sz3, sz);
    EXPECT_EQ(wfx3.nSamplesPerSec, 22050u);
    pGetSoundData(0, nullptr, nullptr, nullptr, &pData3, nullptr, false, nullptr);

    // Clean Destructor -> Constructor restart cycle.
    pDestructor();
    pConstructor(hWnd);
    EXPECT_EQ(pGetSoundExist(2), 0);
    EXPECT_EQ(pGetSoundExist(3), 0);
}

TEST_F(SoundPluginFixture, ThroughputBaselineAndRepeatedLoad) {
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };

    // Prepare 83 unique 2D WAVs and 700 unique mono 3D WAVs.
    const auto baseWavBytes = MakePcmWav(1, 22050, 16, 4410);
    std::vector<std::string> paths2D;
    paths2D.reserve(83);
    for (int i = 0; i < 83; ++i) {
        auto p = WriteTempWav("s2d_" + std::to_string(i) + ".wav", baseWavBytes);
        paths2D.push_back(p.string());
    }
    std::vector<std::string> paths3D;
    paths3D.reserve(700);
    for (int i = 0; i < 700; ++i) {
        auto p = WriteTempWav("s3d_" + std::to_string(i) + ".wav", baseWavBytes);
        paths3D.push_back(p.string());
    }

    // Also prepare [318]-like pool: 4 materials + 7 voices repeated across 9 players.
    std::vector<std::string> sharedPool;
    auto realMat = CopyRealAsset(FpscAudioRoot() / "materials" / "0groundA1.wav", "0groundA1.wav");
    if (!realMat.empty()) {
        sharedPool.push_back(realMat.string());
    } else {
        sharedPool.push_back(WriteTempWav("mat0.wav", baseWavBytes).string());
    }
    for (int i = 1; i < 11; ++i) {
        sharedPool.push_back(WriteTempWav("shared_" + std::to_string(i) + ".wav", baseWavBytes).string());
    }

    // Measure first use separately. First reads of newly created WAVs include
    // filesystem work that varies with the test directory and the host.
    // Each measured pass still builds and destroys every sound from disk.
    struct Sample {
        double load2D, load3D, repeated, clone, exist, remove;
    };
    auto runBatch = [&](Sample& sample) {
        // 1) 83 x LoadSound(2D)
        auto t0 = Clock::now();
        for (int i = 0; i < 83; ++i) {
            pLoadSound3(paths2D[i].data(), 1 + i, 0, 1);
        }
        auto t1 = Clock::now();
        for (int i = 0; i < 83; ++i) {
            ASSERT_EQ(pGetSoundExist(1 + i), 1);
            pDeleteSound(1 + i);
        }

        // 2) 700 x Load3DSound(3D)
        auto t2 = Clock::now();
        for (int i = 0; i < 700; ++i) {
            pLoad3DSound2(paths3D[i].data(), 1000 + i, 1);
        }
        auto t3 = Clock::now();
        for (int i = 0; i < 700; ++i) {
            ASSERT_EQ(pGetSoundExist(1000 + i), 1);
            pDeleteSound(1000 + i);
        }

        // 3) [318]-like: 23 x 2D + 184 x 3D (repeated WAV paths)
        auto t4 = Clock::now();
        for (int i = 0; i < 23; ++i) {
            pLoadSound3(sharedPool[i % sharedPool.size()].data(), 2000 + i, 0, 1);
        }
        for (int i = 0; i < 184; ++i) {
            pLoad3DSound2(sharedPool[i % sharedPool.size()].data(), 3000 + i, 1);
        }
        auto t5 = Clock::now();

        // 4) 50 x CloneSound
        auto t6 = Clock::now();
        for (int i = 0; i < 50; ++i) {
            pCloneSound(4000 + i, 3000 + (i % 184));
        }
        auto t7 = Clock::now();
        for (int i = 0; i < 50; ++i) ASSERT_EQ(pGetSoundExist(4000 + i), 1);
        for (int i = 0; i < 23; ++i) ASSERT_EQ(pGetSoundExist(2000 + i), 1);

        // 5) 10000 x GetSoundExist
        volatile int existSum = 0;
        auto t8 = Clock::now();
        for (int i = 0; i < 10000; ++i) {
            existSum += pGetSoundExist(3000 + (i % 184));
        }
        auto t9 = Clock::now();
        EXPECT_EQ(existSum, 10000);

        // 6) DeleteSound (23 + 184 + 50 = 257)
        auto t10 = Clock::now();
        for (int i = 0; i < 50; ++i) pDeleteSound(4000 + i);
        for (int i = 0; i < 23; ++i) pDeleteSound(2000 + i);
        for (int i = 0; i < 184; ++i) pDeleteSound(3000 + i);
        auto t11 = Clock::now();

        for (int i = 0; i < 184; ++i) ASSERT_EQ(pGetSoundExist(3000 + i), 0);
        sample = {ms(t0, t1), ms(t2, t3), ms(t4, t5),
                  ms(t6, t7), ms(t8, t9), ms(t10, t11)};
    };

    Sample first{};
    ASSERT_NO_FATAL_FAILURE(runBatch(first));
    RecordProperty("first_load_2d_ms", std::to_string(first.load2D));
    RecordProperty("first_load_3d_ms", std::to_string(first.load3D));
    std::array<Sample, 3> samples{};
    for (auto& sample : samples) {
        ASSERT_NO_FATAL_FAILURE(runBatch(sample));
    }
    const auto median = [&](double Sample::*metric) {
        std::array<double, 3> values{samples[0].*metric, samples[1].*metric, samples[2].*metric};
        std::sort(values.begin(), values.end());
        return values[1];
    };
    const double d83 = median(&Sample::load2D);
    const double d700 = median(&Sample::load3D);
    const double d318 = median(&Sample::repeated);
    const double dClone = median(&Sample::clone);
    const double dExist = median(&Sample::exist);
    const double dDel = median(&Sample::remove);
    RecordProperty("median_load_2d_ms", std::to_string(d83));
    RecordProperty("median_load_3d_ms", std::to_string(d700));

    std::printf("[PERF] backend=%s\n", isXAudio2Backend ? "XAudio2" : "DirectSound");
    std::printf("[PERF] 83x LoadSound(2D):        %8.2f ms (%.3f ms/sound)\n", d83, d83 / 83.0);
    std::printf("[PERF] 700x Load3DSound(3D):     %8.2f ms (%.3f ms/sound)\n", d700, d700 / 700.0);
    std::printf("[PERF] [318] 23x2D + 184x3D:     %8.2f ms\n", d318);
    std::printf("[PERF] 50x CloneSound:           %8.2f ms\n", dClone);
    std::printf("[PERF] 10000x GetSoundExist:     %8.2f ms\n", dExist);
    std::printf("[PERF] 257x DeleteSound:         %8.2f ms\n", dDel);

    if (isXAudio2Backend) {
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__)
        EXPECT_LT(d83, 250.0);
        EXPECT_LT(d700, 1000.0);
        EXPECT_LT(d318, 100.0);
        EXPECT_LT(dClone, 50.0);
#else
        (void)d83;
        (void)d700;
        (void)d318;
        (void)dClone;
#endif
    }
}

} // namespace
