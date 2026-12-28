//////////////////////////////////////////////////////////////////////////////////
// INCLUDES / LIBS ///////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

#define _CRT_SECURE_NO_DEPRECATE
#pragma warning(disable : 4996)

#include "CSoundC.h"
#include ".\..\error\cerror.h"
#include ".\..\core\globstruct.h"
#include ".\..\Core\EncryptedFile.h"
#include "WaveLoader.h"
#include "XAudio2Backend.h"

#include <windows.h>
#include <mmsystem.h>
#include <direct.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#pragma comment ( lib, "winmm.lib" )

//////////////////////////////////////////////////////////////////////////////////
// GLOBALS ///////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

DBPRO_GLOBAL CSDKSoundManager   m_SDKSoundManager;
DBPRO_GLOBAL sSoundData*        m_ptr = nullptr;
DBPRO_GLOBAL HWND               m_hWnd = nullptr;

DBPRO_GLOBAL XAudio2Backend     g_AudioBackend;
DBPRO_GLOBAL PcmSoundCache      g_PcmCache;

DBPRO_GLOBAL SoundVec3          vecListenerPosition{};
DBPRO_GLOBAL SoundVec3          vecListenerAngle{};
DBPRO_GLOBAL UINT               g_wDeviceID = 0;
DBPRO_GLOBAL int                g_iSoundToRecordOver = 0;
DBPRO_GLOBAL GlobStruct*        g_pGlob = nullptr;

//////////////////////////////////////////////////////////////////////////////////
// INTERNAL HELPERS //////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

namespace {

static DWORD FloatToDwordBits(float v) noexcept {
    DWORD bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

static void SetInternalFunctionCode(DWORD code) noexcept {
    if (g_pGlob) {
        g_pGlob->dwInternalFunctionCode = code;
    }
}

static void ReleaseSoundVoice(sSoundData& entry) noexcept {
    if (entry.pVoice) {
        if (entry.pcmData) {
            g_AudioBackend.RecycleVoice(entry.pcmData->format, entry.pVoice);
        } else {
            g_AudioBackend.DestroyVoiceImmediate(entry.pVoice);
        }
        entry.pVoice = nullptr;
    }
}

static void DestroySoundVoice(sSoundData& entry) noexcept {
    if (entry.pVoice) {
        g_AudioBackend.DestroyVoiceImmediate(entry.pVoice);
        entry.pVoice = nullptr;
    }
}

static bool EnsureVoiceReady(sSoundData& entry) {
    if (!entry.pcmData || entry.pcmData->pcmBytes.empty()) {
        return false;
    }
    if (!entry.pVoice) {
        entry.pVoice = g_AudioBackend.AcquireVoice(entry.pcmData->format);
        if (!entry.pVoice) {
            return false;
        }
        entry.bSpatialDirty = true;
    }
    g_AudioBackend.SetVoiceVolume(entry.pVoice, entry.iVolume, entry.bVolumeIsDb);
    g_AudioBackend.SetVoiceSpeed(entry.pVoice, entry.pcmData->baseSampleRate(), entry.iFrequency);
    if (entry.b3D) {
        g_AudioBackend.Apply3DMatrix(
            entry.pVoice,
            entry.pcmData->channels(),
            entry.vecPosition.x,
            entry.vecPosition.y,
            entry.vecPosition.z);
        entry.bSpatialDirty = false;
        entry.uAppliedListenerVersion = g_AudioBackend.ListenerVersion();
    } else {
        g_AudioBackend.ApplyPanMatrix(entry.pVoice, entry.pcmData->channels(), entry.iPan);
    }
    return true;
}

static bool StartPlaybackOneShot(sSoundData& entry, uint32_t startByteOffset) {
    if (!entry.pcmData || entry.pcmData->format.nBlockAlign == 0) {
        return false;
    }
    const uint32_t totalFrames = entry.pcmData->frameCount();
    const uint32_t startFrame = startByteOffset / entry.pcmData->format.nBlockAlign;
    if (startFrame >= totalFrames) {
        ReleaseSoundVoice(entry);
        entry.bPlaying = false;
        entry.bLoop = false;
        entry.bPause = false;
        return true;
    }

    if (!EnsureVoiceReady(entry)) {
        entry.bPlaying = false;
        return false;
    }

    entry.pVoice->Stop(0);
    entry.pVoice->FlushSourceBuffers();

    XAUDIO2_BUFFER buffer{};
    buffer.AudioBytes = static_cast<UINT32>(entry.pcmData->pcmBytes.size());
    buffer.pAudioData = entry.pcmData->pcmBytes.data();
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    buffer.PlayBegin = startFrame;
    buffer.PlayLength = totalFrames - startFrame;

    if (FAILED(entry.pVoice->SubmitSourceBuffer(&buffer)) ||
        FAILED(entry.pVoice->Start(0))) {
        ReleaseSoundVoice(entry);
        entry.bPlaying = false;
        return false;
    }

    entry.bPause = false;
    entry.bLoop = false;
    entry.bPlaying = true;
    return true;
}

static bool StartPlaybackLooped(sSoundData& entry, int startByte, int endByte, int initialByte) {
    if (!entry.pcmData || entry.pcmData->format.nBlockAlign == 0) {
        return false;
    }
    const uint32_t totalFrames = entry.pcmData->frameCount();
    if (totalFrames == 0) {
        entry.bPlaying = false;
        return false;
    }

    const uint32_t blockAlign = entry.pcmData->format.nBlockAlign;
    const uint32_t loopStart = (startByte >= 0)
        ? std::min<uint32_t>(static_cast<uint32_t>(startByte) / blockAlign, totalFrames - 1u)
        : 0u;
    const uint32_t loopEnd = (endByte > 0)
        ? std::clamp<uint32_t>(static_cast<uint32_t>(endByte) / blockAlign, loopStart + 1u, totalFrames)
        : totalFrames;
    const uint32_t initialFrame = (initialByte >= 0)
        ? std::min<uint32_t>(static_cast<uint32_t>(initialByte) / blockAlign, loopEnd - 1u)
        : 0u;

    if (!EnsureVoiceReady(entry)) {
        entry.bPlaying = false;
        return false;
    }

    entry.pVoice->Stop(0);
    entry.pVoice->FlushSourceBuffers();

    HRESULT hr = S_OK;
    if (initialFrame <= loopStart) {
        XAUDIO2_BUFFER buffer{};
        buffer.AudioBytes = static_cast<UINT32>(entry.pcmData->pcmBytes.size());
        buffer.pAudioData = entry.pcmData->pcmBytes.data();
        buffer.PlayBegin = initialFrame;
        buffer.PlayLength = loopEnd - initialFrame;
        buffer.LoopBegin = loopStart;
        buffer.LoopLength = loopEnd - loopStart;
        buffer.LoopCount = XAUDIO2_LOOP_INFINITE;
        hr = entry.pVoice->SubmitSourceBuffer(&buffer);
    } else {
        // Intro plays from initialFrame to loopEnd, then loops [loopStart, loopEnd).
        XAUDIO2_BUFFER intro{};
        intro.AudioBytes = static_cast<UINT32>(entry.pcmData->pcmBytes.size());
        intro.pAudioData = entry.pcmData->pcmBytes.data();
        intro.PlayBegin = initialFrame;
        intro.PlayLength = loopEnd - initialFrame;

        XAUDIO2_BUFFER loop{};
        loop.AudioBytes = static_cast<UINT32>(entry.pcmData->pcmBytes.size());
        loop.pAudioData = entry.pcmData->pcmBytes.data();
        loop.PlayBegin = loopStart;
        loop.PlayLength = loopEnd - loopStart;
        loop.LoopBegin = loopStart;
        loop.LoopLength = loopEnd - loopStart;
        loop.LoopCount = XAUDIO2_LOOP_INFINITE;

        hr = entry.pVoice->SubmitSourceBuffer(&intro);
        if (SUCCEEDED(hr)) {
            hr = entry.pVoice->SubmitSourceBuffer(&loop);
        }
    }

    if (FAILED(hr) || FAILED(entry.pVoice->Start(0))) {
        ReleaseSoundVoice(entry);
        entry.bPlaying = false;
        entry.bLoop = false;
        return false;
    }

    entry.iLoopStartPos = startByte;
    entry.iLoopEndPos = endByte;
    entry.bPause = false;
    entry.bLoop = true;
    entry.bPlaying = true;
    return true;
}

static bool IsVoiceFinished(sSoundData& entry) noexcept {
    if (!entry.pVoice) return true;
    XAUDIO2_VOICE_STATE state{};
    entry.pVoice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return state.BuffersQueued == 0;
}

static bool ValidateExistingSound(int iID) {
    if (iID < 1 || iID > MAXIMUMVALUE) {
        RunTimeError(RUNTIMEERROR_SOUNDNUMBERILLEGAL);
        return false;
    }
    if (!UpdatePtr(iID)) {
        RunTimeError(RUNTIMEERROR_SOUNDNOTEXIST);
        return false;
    }
    return true;
}

static void PopulateDefaultEntry(sSoundData& entry,
                                 std::shared_ptr<const PcmSoundData> pcm,
                                 bool b3DSound) noexcept {
    entry.pcmData = std::move(pcm);
    entry.pVoice = nullptr;
    entry.b3D = b3DSound;
    entry.bPlaying = false;
    entry.bLoop = false;
    entry.bPause = false;
    entry.bRecorded = false;
    entry.bVolumeIsDb = false;
    entry.bSpatialDirty = true;
    entry.iVolume = 100;
    entry.iPan = 0;
    entry.iFrequency = entry.pcmData ? static_cast<int>(entry.pcmData->baseSampleRate()) : 22050;
    entry.iLoopStartPos = -1;
    entry.iLoopEndPos = -1;
    entry.uAppliedListenerVersion = 0;
    entry.vecPosition = SoundVec3{};
    entry.vecLast = SoundVec3{};
}

} // namespace

//////////////////////////////////////////////////////////////////////////////////
// INTERNAL FUNCTIONS ////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

DARKSDK void Constructor ( HWND hWnd )
{
    m_hWnd = hWnd;
    vecListenerPosition = SoundVec3{};
    vecListenerAngle = SoundVec3{};
    g_AudioBackend.Initialize(m_hWnd);
}

DARKSDK void Destructor ( void )
{
    // Destroy source voices before mastering voice & IXAudio2.
    m_SDKSoundManager.ShutDown([](sSoundData& entry) {
        DestroySoundVoice(entry);
    });
    m_ptr = nullptr;
    g_PcmCache.Clear();
    g_AudioBackend.Shutdown();
}

DARKSDK bool UpdatePtr ( int iID )
{
    m_ptr = m_SDKSoundManager.GetData(iID);
    return m_ptr != nullptr;
}

DARKSDK sSoundData* GetSound( int iID )
{
    return m_SDKSoundManager.GetData(iID);
}

DARKSDK void SetErrorHandler ( LPVOID pErrorHandlerPtr )
{
    g_pErrorHandler = (CRuntimeErrorHandler*)pErrorHandlerPtr;
}

DARKSDK void PassCoreData( LPVOID pGlobPtr )
{
    g_pGlob = (GlobStruct*)pGlobPtr;
}

DARKSDK void RefreshD3D ( int /*iMode*/ )
{
}

DARKSDK void Update ( void )
{
    if (!g_AudioBackend.GetExists()) {
        return;
    }
    const uint64_t listenerVer = g_AudioBackend.ListenerVersion();
    m_SDKSoundManager.ForEach([listenerVer](int /*id*/, sSoundData& entry) {
        if (!entry.bPlaying || !entry.pVoice) {
            return;
        }
        if (!entry.bPause && !entry.bLoop && IsVoiceFinished(entry)) {
            ReleaseSoundVoice(entry);
            entry.bPlaying = false;
            return;
        }
        if (entry.b3D && entry.pcmData &&
            (entry.bSpatialDirty || entry.uAppliedListenerVersion != listenerVer)) {
            g_AudioBackend.Apply3DMatrix(
                entry.pVoice,
                entry.pcmData->channels(),
                entry.vecPosition.x,
                entry.vecPosition.y,
                entry.vecPosition.z);
            entry.bSpatialDirty = false;
            entry.uAppliedListenerVersion = listenerVer;
        }
    });
}

//
// SDK Functions
//

DARKSDK float GetSoundPositionX ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0.0f;
    if (!UpdatePtr(iID)) {
        Error("GetSoundPositionX - sound does not exist");
        return 0.0f;
    }
    return m_ptr->vecPosition.x;
}

DARKSDK float GetSoundPositionY ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0.0f;
    if (!UpdatePtr(iID)) {
        Error("GetSoundPositionY - sound does not exist");
        return 0.0f;
    }
    return m_ptr->vecPosition.y;
}

DARKSDK float GetSoundPositionZ ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0.0f;
    if (!UpdatePtr(iID)) {
        Error("GetSoundPositionZ - sound does not exist");
        return 0.0f;
    }
    return m_ptr->vecPosition.z;
}

DARKSDK float GetListenerPositionX ( void ) { return vecListenerPosition.x; }
DARKSDK float GetListenerPositionY ( void ) { return vecListenerPosition.y; }
DARKSDK float GetListenerPositionZ ( void ) { return vecListenerPosition.z; }
DARKSDK float GetListenerAngleX ( void ) { return vecListenerAngle.x; }
DARKSDK float GetListenerAngleY ( void ) { return vecListenerAngle.y; }
DARKSDK float GetListenerAngleZ ( void ) { return vecListenerAngle.z; }

DARKSDK BOOL DB_FileExist(char* Filename)
{
    if (!Filename || Filename[0] == '\0') return FALSE;
    HANDLE hfile = CreateFileA(Filename, GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hfile == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(hfile);
    return TRUE;
}

DARKSDK void DB_GetWinTemp(LPSTR pWindowsTempDirectory)
{
    if (!pWindowsTempDirectory) return;
    char CurrentDirectory[_MAX_PATH] = {};
    getcwd(CurrentDirectory, _MAX_PATH);

    GetTempPathA(_MAX_PATH, pWindowsTempDirectory);
    if (stricmp(pWindowsTempDirectory, CurrentDirectory) != 0) {
        chdir(pWindowsTempDirectory);
        mkdir("dbpdata");
        const size_t len = std::strlen(pWindowsTempDirectory);
        if (len > 0 && pWindowsTempDirectory[len - 1] != '\\') {
            std::strcat(pWindowsTempDirectory, "\\");
        }
        std::strcat(pWindowsTempDirectory, "dbpdata");
        chdir(CurrentDirectory);
    } else {
        GetWindowsDirectoryA(pWindowsTempDirectory, _MAX_PATH);
        _chdir(pWindowsTempDirectory);
        mkdir("temp");
        chdir("temp");
        mkdir("dbpdata");
        std::strcat(pWindowsTempDirectory, "\\temp\\dbpdata");
        chdir(CurrentDirectory);
    }
}

DARKSDK void LoadRawSoundCore ( LPSTR szFilename, int iID, bool b3DSound, int iSilentFail, int /*iGlobalSound*/ )
{
    SetInternalFunctionCode(15001);
    if (!g_AudioBackend.GetExists()) {
        return;
    }

    if (iID < 1 || iID > MAXIMUMVALUE) {
        if (iSilentFail == 0) RunTimeError(RUNTIMEERROR_SOUNDNUMBERILLEGAL);
        return;
    }
    if (UpdatePtr(iID)) {
        if (iSilentFail == 0) RunTimeError(RUNTIMEERROR_SOUNDALREADYEXISTS);
        return;
    }
    if (!szFilename || szFilename[0] == '\0') {
        if (iSilentFail == 0) RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
        return;
    }

    try {
        SetInternalFunctionCode(15002);
        auto pcm = g_PcmCache.LoadOrGet(szFilename);
        if (!pcm || pcm->pcmBytes.empty()) {
            if (iSilentFail == 0) RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
            return;
        }

        SetInternalFunctionCode(15003);
        sSoundData* entry = m_SDKSoundManager.Create(iID);
        if (!entry) {
            if (iSilentFail == 0) RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
            return;
        }
        PopulateDefaultEntry(*entry, std::move(pcm), b3DSound);
        m_ptr = entry;
        SetInternalFunctionCode(15031);
    } catch (...) {
        m_SDKSoundManager.Delete(iID, [](sSoundData& e) { ReleaseSoundVoice(e); });
        m_ptr = nullptr;
        if (iSilentFail == 0) RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
    }
}

DARKSDK BOOL SaveWAVDataToFile(HANDLE hfile, char* wavedata, DWORD sizeofdata, DWORD /*nSamplesPerSec*/, WAVEFORMATEX wfx)
{
    if (hfile == INVALID_HANDLE_VALUE || !wavedata) return FALSE;
    DWORD bw = 0;

    DWORD dwRiff = ('R') + ('I' << 8) + ('F' << 16) + ('F' << 24);
    DWORD dwType = ('W') + ('A' << 8) + ('V' << 16) + ('E' << 24);
    DWORD dwLength = sizeofdata + 36;
    WriteFile(hfile, &dwRiff, 4, &bw, nullptr);
    WriteFile(hfile, &dwLength, 4, &bw, nullptr);
    WriteFile(hfile, &dwType, 4, &bw, nullptr);

    dwType = ('f') + ('m' << 8) + ('t' << 16) + (' ' << 24);
    dwLength = sizeof(WAVEFORMATEX) - 2;
    WriteFile(hfile, &dwType, 4, &bw, nullptr);
    WriteFile(hfile, &dwLength, 4, &bw, nullptr);
    WriteFile(hfile, &wfx, dwLength, &bw, nullptr);

    dwType = ('d') + ('a' << 8) + ('t' << 16) + ('a' << 24);
    dwLength = sizeofdata;
    WriteFile(hfile, &dwType, 4, &bw, nullptr);
    WriteFile(hfile, &dwLength, 4, &bw, nullptr);
    WriteFile(hfile, wavedata, dwLength, &bw, nullptr);
    return TRUE;
}

DARKSDK BOOL DB_SaveWAVFile(char* filename, LPSTR pData, DWORD dwDataSize, DWORD nSamplesPerSec, WAVEFORMATEX wfx)
{
    if (!filename || !pData) return FALSE;
    HANDLE hFile = CreateFileA(filename, GENERIC_WRITE, FILE_SHARE_WRITE, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return FALSE;
    const BOOL ok = SaveWAVDataToFile(hFile, pData, dwDataSize, nSamplesPerSec, wfx);
    CloseHandle(hFile);
    return ok;
}

//
// DBV1 Commands
//

DARKSDK void LoadRawSound ( LPSTR szFilename, int iID, bool bFlag, int iSilentFail, int iGlobalSound )
{
    if (!szFilename || szFilename[0] == '\0') {
        if (g_AudioBackend.GetExists() && iSilentFail == 0) {
            RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
        }
        return;
    }

    char VirtualFilename[_MAX_PATH] = {};
    strncpy_s(VirtualFilename, szFilename, _TRUNCATE);
    if (g_pGlob && g_pGlob->UpdateFilenameFromVirtualTable) {
        g_pGlob->UpdateFilenameFromVirtualTable(VirtualFilename);
    }

    CheckForWorkshopFile(VirtualFilename);

    if (g_pGlob && g_pGlob->Decrypt) {
        g_pGlob->Decrypt(VirtualFilename);
    }
    LoadRawSoundCore(VirtualFilename, iID, bFlag, iSilentFail, iGlobalSound);
    if (g_pGlob && g_pGlob->Encrypt) {
        g_pGlob->Encrypt(VirtualFilename);
    }
}

DARKSDK void LoadSound ( LPSTR szFilename, int iID )
{
    LoadRawSound(szFilename, iID, false, 0, 0);
}

DARKSDK void LoadSound ( LPSTR szFilename, int iID, int /*iFlag*/ )
{
    LoadRawSound(szFilename, iID, false, 0, 0);
}

DARKSDK void LoadSound ( LPSTR szFilename, int iID, int /*iFlag*/, int iSilentFail )
{
    LoadRawSound(szFilename, iID, false, iSilentFail, 0);
}

DARKSDK void LoadSound ( LPSTR szFilename, int iID, int /*iFlag*/, int iSilentFail, int iGlobalSound )
{
    LoadRawSound(szFilename, iID, false, iSilentFail, iGlobalSound);
}

DARKSDK void PlaySound ( int iID )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    StartPlaybackOneShot(*m_ptr, 0u);
}

DARKSDK void PlaySoundOffset ( int iID, int iOffset )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    if (iOffset < 0 || iOffset > MAXIMUMVALUE) {
        RunTimeError(RUNTIMEERROR_SOUNDERROR);
        return;
    }
    StartPlaybackOneShot(*m_ptr, static_cast<uint32_t>(iOffset));
}

DARKSDK void CloneSound ( int iDestination, int iSource )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iSource)) return;
    sSoundData* src = m_ptr;

    if (iDestination < 1 || iDestination > MAXIMUMVALUE) {
        RunTimeError(RUNTIMEERROR_SOUNDNUMBERILLEGAL);
        return;
    }
    if (UpdatePtr(iDestination)) {
        RunTimeError(RUNTIMEERROR_SOUNDALREADYEXISTS);
        return;
    }

    try {
        sSoundData* dst = m_SDKSoundManager.Create(iDestination);
        if (!dst) {
            RunTimeError(RUNTIMEERROR_SOUNDCANNOTBECLONED);
            return;
        }
        dst->pcmData = src->pcmData;
        dst->pVoice = nullptr;
        dst->b3D = src->b3D;
        dst->bPlaying = false;
        dst->bLoop = false;
        dst->bPause = false;
        dst->bRecorded = false;
        dst->bVolumeIsDb = src->bVolumeIsDb;
        dst->bSpatialDirty = true;
        dst->iVolume = src->iVolume;
        dst->iPan = src->iPan;
        dst->iFrequency = src->iFrequency;
        dst->iLoopStartPos = src->iLoopStartPos;
        dst->iLoopEndPos = src->iLoopEndPos;
        dst->uAppliedListenerVersion = 0;
        dst->vecPosition = src->vecPosition;
        dst->vecLast = src->vecLast;
        m_ptr = dst;
    } catch (...) {
        m_SDKSoundManager.Delete(iDestination, [](sSoundData& e) { ReleaseSoundVoice(e); });
        m_ptr = nullptr;
        RunTimeError(RUNTIMEERROR_SOUNDCANNOTBECLONED);
    }
}

DARKSDK void DeleteSound ( int iID )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    m_SDKSoundManager.Delete(iID, [](sSoundData& entry) {
        ReleaseSoundVoice(entry);
    });
    m_ptr = nullptr;
}

DARKSDK void LoopSound ( int iID, int iStart, int iEnd, int iInitialPos )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    StartPlaybackLooped(*m_ptr, iStart, iEnd, iInitialPos);
}

DARKSDK void LoopSound ( int iID )
{
    LoopSound(iID, -1, -1, -1);
}

DARKSDK void LoopSound ( int iID, int iStart )
{
    LoopSound(iID, iStart, -1, -1);
}

DARKSDK void LoopSound ( int iID, int iStart, int iEnd )
{
    LoopSound(iID, iStart, iEnd, -1);
}

DARKSDK void StopSound ( int iID )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;

    ReleaseSoundVoice(*m_ptr);
    m_ptr->bPlaying = false;
    m_ptr->bLoop = false;
    m_ptr->bPause = false;
}

DARKSDK void ResumeSound ( int iID )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;

    m_ptr->bPause = false;
    if (m_ptr->pVoice) {
        if (SUCCEEDED(m_ptr->pVoice->Start(0))) {
            m_ptr->bPlaying = true;
        }
        return;
    }
    if (m_ptr->bLoop) {
        StartPlaybackLooped(*m_ptr, m_ptr->iLoopStartPos, m_ptr->iLoopEndPos, -1);
    } else if (m_ptr->bPlaying) {
        StartPlaybackOneShot(*m_ptr, 0u);
    }
}

DARKSDK void PauseSound ( int iID )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;

    m_ptr->bPause = true;
    if (m_ptr->pVoice) {
        m_ptr->pVoice->Stop(0);
    }
}

DARKSDK void SetSoundPan ( int iID, int iPan )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    if (iPan < -10000 || iPan > 10000) {
        RunTimeError(RUNTIMEERROR_SOUNDPANVALUEILLEGAL);
        return;
    }

    m_ptr->iPan = iPan;
    if (!m_ptr->b3D && m_ptr->pVoice && m_ptr->pcmData) {
        g_AudioBackend.ApplyPanMatrix(m_ptr->pVoice, m_ptr->pcmData->channels(), iPan);
    }
}

DARKSDK void SetSoundSpeed ( int iID, int iFrequency )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    if (iFrequency < 100 || iFrequency > 100000) {
        RunTimeError(RUNTIMEERROR_SOUNDFREQILLEGAL);
        return;
    }

    m_ptr->iFrequency = iFrequency;
    if (m_ptr->pVoice && m_ptr->pcmData) {
        g_AudioBackend.SetVoiceSpeed(m_ptr->pVoice, m_ptr->pcmData->baseSampleRate(), iFrequency);
    }
}

DARKSDK void SetSoundVolume ( int iID, int iVolume )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    if (iVolume < 0 || iVolume > 100) {
        RunTimeError(RUNTIMEERROR_SOUNDVOLUMEILLEGAL);
        return;
    }

    m_ptr->iVolume = iVolume;
    m_ptr->bVolumeIsDb = false;
    if (m_ptr->pVoice) {
        g_AudioBackend.SetVoiceVolume(m_ptr->pVoice, iVolume, false);
    }
}

DARKSDK void dbSetSoundVolumeEx ( int iID, int iDecibels )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;

    m_ptr->iVolume = iDecibels;
    m_ptr->bVolumeIsDb = true;
    if (m_ptr->pVoice) {
        g_AudioBackend.SetVoiceVolume(m_ptr->pVoice, iDecibels, true);
    }
}

DARKSDK void RecordSound ( int iID, int iCaptureDuration )
{
    if (!g_AudioBackend.GetExists()) return;
    if (iID < 1 || iID > MAXIMUMVALUE) {
        RunTimeError(RUNTIMEERROR_SOUNDNUMBERILLEGAL);
        return;
    }

    if (g_iSoundToRecordOver > 0) {
        StopRecordingSound();
    }

    m_SDKSoundManager.Delete(iID, [](sSoundData& entry) { ReleaseSoundVoice(entry); });

    MCI_OPEN_PARMS mciOpenParms{};
    mciOpenParms.lpstrElementName = "";
    mciOpenParms.lpstrDeviceType = "waveaudio";
    if (mciSendCommand(0, MCI_OPEN, MCI_OPEN_ELEMENT | MCI_OPEN_TYPE,
                       reinterpret_cast<DWORD_PTR>(&mciOpenParms))) {
        return;
    }

    g_wDeviceID = mciOpenParms.wDeviceID;

    MCI_RECORD_PARMS mciRecordParms{};
    mciRecordParms.dwTo = static_cast<DWORD>(std::max(0, iCaptureDuration));
    if (mciSendCommand(g_wDeviceID, MCI_RECORD, MCI_TO,
                       reinterpret_cast<DWORD_PTR>(&mciRecordParms)) == 0) {
        g_iSoundToRecordOver = iID;
    } else {
        mciSendCommand(g_wDeviceID, MCI_CLOSE, 0, 0);
        g_wDeviceID = 0;
    }
}

DARKSDK void RecordSound ( int iID )
{
    RecordSound(iID, 5000);
}

DARKSDK void StopRecordingSound ( void )
{
    if (!g_AudioBackend.GetExists()) return;
    if (g_iSoundToRecordOver == 0) return;

    char path[_MAX_PATH] = {};
    DB_GetWinTemp(path);
    char file[_MAX_PATH] = {};
    wsprintfA(file, "%s\\tempfile%d.wav", path, g_iSoundToRecordOver);

    mciSendCommand(g_wDeviceID, MCI_STOP, 0, 0);

    MCI_SAVE_PARMS mciSaveParms{};
    mciSaveParms.lpfilename = file;
    if (mciSendCommand(g_wDeviceID, MCI_SAVE, MCI_SAVE_FILE | MCI_WAIT,
                       reinterpret_cast<DWORD_PTR>(&mciSaveParms)) == 0) {
        m_SDKSoundManager.Delete(g_iSoundToRecordOver, [](sSoundData& entry) { ReleaseSoundVoice(entry); });
        if (DB_FileExist(file)) {
            LoadRawSound(file, g_iSoundToRecordOver, false, 0, 0);
            if (UpdatePtr(g_iSoundToRecordOver)) {
                m_ptr->bRecorded = true;
            }
        }
    }

    mciSendCommand(g_wDeviceID, MCI_CLOSE, 0, 0);
    g_wDeviceID = 0;
    g_iSoundToRecordOver = 0;
}

DARKSDK void SaveSound ( LPSTR szFilename, int iID )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;

    if (m_ptr->bRecorded) {
        char path[_MAX_PATH] = {};
        DB_GetWinTemp(path);
        char file[_MAX_PATH] = {};
        wsprintfA(file, "%s\\tempfile%d.wav", path, iID);
        if (!DB_FileExist(file)) {
            m_ptr->bRecorded = false;
        } else if (szFilename && szFilename[0] != '\0') {
            CopyFileA(file, szFilename, FALSE);
        } else {
            RunTimeError(RUNTIMEERROR_SOUNDSAVEFAILED);
            return;
        }
    }
    if (!m_ptr->bRecorded) {
        RunTimeError(RUNTIMEERROR_SOUNDSAVEFAILED);
    }
}

DARKSDK void Load3DSound ( LPSTR szFilename, int iID )
{
    LoadRawSound(szFilename, iID, true, 0, 0);
}

DARKSDK void Load3DSound ( LPSTR szFilename, int iID, int iSilentFail )
{
    LoadRawSound(szFilename, iID, true, iSilentFail, 0);
}

DARKSDK void Load3DSound ( LPSTR szFilename, int iID, int iSilentFail, int iGlobalSound )
{
    LoadRawSound(szFilename, iID, true, iSilentFail, iGlobalSound);
}

DARKSDK void PositionSound ( int iID, float fX, float fY, float fZ )
{
    if (!g_AudioBackend.GetExists()) return;
    if (!ValidateExistingSound(iID)) return;
    if (!m_ptr->b3D) return;

    fX /= 100.0f;
    fY /= 100.0f;
    fZ /= 100.0f;

    m_ptr->vecPosition = SoundVec3{ fX, fY, fZ };
    const float dx = m_ptr->vecLast.x - fX;
    const float dy = m_ptr->vecLast.y - fY;
    const float dz = m_ptr->vecLast.z - fZ;
    if ((dx * dx + dy * dy + dz * dz) > (0.09f * 0.09f)) {
        m_ptr->vecLast = m_ptr->vecPosition;
        m_ptr->bSpatialDirty = true;
        if (m_ptr->pVoice && m_ptr->pcmData && m_ptr->bPlaying) {
            g_AudioBackend.Apply3DMatrix(
                m_ptr->pVoice, m_ptr->pcmData->channels(), fX, fY, fZ);
            m_ptr->bSpatialDirty = false;
            m_ptr->uAppliedListenerVersion = g_AudioBackend.ListenerVersion();
        }
    }
}

DARKSDK void PositionListener ( float fX, float fY, float fZ )
{
    if (!g_AudioBackend.GetExists()) return;
    fX /= 100.0f;
    fY /= 100.0f;
    fZ /= 100.0f;
    vecListenerPosition = SoundVec3{ fX, fY, fZ };
    g_AudioBackend.SetListenerPosition(fX, fY, fZ);
}

DARKSDK void RotateListener ( float fX, float fY, float fZ )
{
    if (!g_AudioBackend.GetExists()) return;
    vecListenerAngle = SoundVec3{ fX, fY, fZ };
    g_AudioBackend.SetListenerOrientationAngles(fX, fY, fZ);
}

DARKSDK void ScaleListener ( float fScale )
{
    if (!g_AudioBackend.GetExists()) return;
    g_AudioBackend.SetListenerScale(fScale);
}

DARKSDK void SetEAX ( int /*iEffect*/ )
{
    RunTimeError(RUNTIMEERROR_COMMANDNOWOBSOLETE);
}

DARKSDK int GetSoundExist ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (iID < 1 || iID > MAXIMUMVALUE) {
        RunTimeError(RUNTIMEERROR_SOUNDNUMBERILLEGAL);
        return 0;
    }
    return UpdatePtr(iID) ? 1 : 0;
}

DARKSDK int GetSoundType ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return m_ptr->b3D ? 1 : 0;
}

DARKSDK int GetSoundPlaying ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    if (m_ptr->bPlaying && !m_ptr->bPause && !m_ptr->bLoop &&
        m_ptr->pVoice && IsVoiceFinished(*m_ptr)) {
        ReleaseSoundVoice(*m_ptr);
        m_ptr->bPlaying = false;
    }
    return m_ptr->bPlaying ? 1 : 0;
}

DARKSDK int GetSoundLooping ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return m_ptr->bLoop ? 1 : 0;
}

DARKSDK int GetSoundPaused ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return m_ptr->bPause ? 1 : 0;
}

DARKSDK int GetSoundPan ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    if (m_ptr->b3D) return 0;
    return m_ptr->iPan;
}

DARKSDK int GetSoundSpeed ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return m_ptr->iFrequency;
}

DARKSDK int GetSoundVolume ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return m_ptr->iVolume;
}

DARKSDK DWORD GetSoundPositionXEx ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return FloatToDwordBits(m_ptr->vecPosition.x * 100.0f);
}

DARKSDK DWORD GetSoundPositionYEx ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return FloatToDwordBits(m_ptr->vecPosition.y * 100.0f);
}

DARKSDK DWORD GetSoundPositionZEx ( int iID )
{
    if (!g_AudioBackend.GetExists()) return 0;
    if (!ValidateExistingSound(iID)) return 0;
    return FloatToDwordBits(m_ptr->vecPosition.z * 100.0f);
}

DARKSDK DWORD GetListenerPositionXEx ( void ) { return FloatToDwordBits(vecListenerPosition.x * 100.0f); }
DARKSDK DWORD GetListenerPositionYEx ( void ) { return FloatToDwordBits(vecListenerPosition.y * 100.0f); }
DARKSDK DWORD GetListenerPositionZEx ( void ) { return FloatToDwordBits(vecListenerPosition.z * 100.0f); }
DARKSDK DWORD GetListenerAngleXEx ( void ) { return FloatToDwordBits(vecListenerAngle.x); }
DARKSDK DWORD GetListenerAngleYEx ( void ) { return FloatToDwordBits(vecListenerAngle.y); }
DARKSDK DWORD GetListenerAngleZEx ( void ) { return FloatToDwordBits(vecListenerAngle.z); }

//
// Data Access Functions (exact ABI contract with DBProMemblocksDebug.dll)
//

DARKSDK void GetSoundData( int iID, DWORD* dwBitsPerSecond, DWORD* Frequency, DWORD* Duration, LPSTR* pData, DWORD* dwDataSize, bool bLockData, WAVEFORMATEX* wfx )
{
    if (bLockData) {
        if (!UpdatePtr(iID) || !m_ptr->pcmData) {
            return;
        }
        const PcmSoundData& pcm = *m_ptr->pcmData;
        const size_t dataBytes = pcm.pcmBytes.size();
        if (wfx) {
            std::memcpy(wfx, &pcm.format, sizeof(WAVEFORMATEX));
        }
        if (Frequency) {
            const DWORD bytesPerSample = (pcm.format.wBitsPerSample >= 8) ? (pcm.format.wBitsPerSample / 8u) : 1u;
            *Frequency = pcm.format.nAvgBytesPerSec / bytesPerSample;
        }
        if (dwBitsPerSecond) {
            *dwBitsPerSecond = pcm.bitsPerSecond();
        }
        if (Duration) {
            *Duration = pcm.durationSeconds();
        }
        if (dwDataSize) {
            *dwDataSize = static_cast<DWORD>(dataBytes);
        }
        if (pData) {
            try {
                LPSTR buf = new char[dataBytes];
                if (dataBytes > 0) {
                    std::memcpy(buf, pcm.pcmBytes.data(), dataBytes);
                }
                *pData = buf;
            } catch (...) {
                *pData = nullptr;
                if (dwDataSize) *dwDataSize = 0;
            }
        }
    } else if (pData && *pData) {
        delete[] *pData;
        *pData = nullptr;
    }
}

DARKSDK void SetSoundData( int iID, DWORD /*dwBitsPerSecond*/, DWORD /*Frequency*/, DWORD /*Duration*/, LPSTR pData, DWORD dwDataSize, WAVEFORMATEX wfx )
{
    if (!g_AudioBackend.GetExists()) return;
    if (iID < 1 || iID > MAXIMUMVALUE) {
        RunTimeError(RUNTIMEERROR_SOUNDNUMBERILLEGAL);
        return;
    }
    if (UpdatePtr(iID)) {
        DeleteSound(iID);
    }

    auto pcm = LoadPcmFromMemory(wfx, reinterpret_cast<const uint8_t*>(pData), dwDataSize);
    if (!pcm) {
        RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
        return;
    }

    try {
        sSoundData* entry = m_SDKSoundManager.Create(iID);
        if (!entry) {
            RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
            return;
        }
        PopulateDefaultEntry(*entry, std::move(pcm), false);
        m_ptr = entry;
    } catch (...) {
        m_SDKSoundManager.Delete(iID, [](sSoundData& e) { ReleaseSoundVoice(e); });
        m_ptr = nullptr;
        RunTimeError(RUNTIMEERROR_SOUNDLOADFAILED);
    }
}

// Legacy DirectSound accessor stubs (exact x64 mangled ABI preserved).
DARKSDK IDirectSound8* GetSoundInterface ( void )
{
    return nullptr;
}

DARKSDK IDirectSound3DBuffer* GetSoundBuffer ( int iID )
{
    if (iID < 1 || iID > MAXIMUMVALUE) {
        RunTimeError(RUNTIMEERROR_SOUNDNUMBERILLEGAL);
        return nullptr;
    }
    if (!UpdatePtr(iID)) {
        RunTimeError(RUNTIMEERROR_SOUNDNOTEXIST);
        return nullptr;
    }
    return nullptr;
}

//////////////////////////////////////////////////////////////////////////////////
// DARK SDK SECTION //////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

#ifdef DARKSDK_COMPILE

void ConstructorSound ( HWND hWnd ) { Constructor(hWnd); }
void DestructorSound ( void ) { Destructor(); }
void SetErrorHandlerSound ( LPVOID pErrorHandlerPtr ) { SetErrorHandler(pErrorHandlerPtr); }
void PassCoreDataSound ( LPVOID pGlobPtr ) { PassCoreData(pGlobPtr); }
void RefreshD3DSound ( int iMode ) { RefreshD3D(iMode); }
void UpdateSound ( void ) { Update(); }

void dbLoadSound ( LPSTR szFilename, int iID ) { LoadSound(szFilename, iID); }
void dbLoadSound ( LPSTR szFilename, int iID, int iFlag ) { LoadSound(szFilename, iID, iFlag); }
void dbCloneSound ( int iDestination, int iSource ) { CloneSound(iDestination, iSource); }
void dbDeleteSound ( int iID ) { DeleteSound(iID); }

void dbPlaySound ( int iID ) { PlaySound(iID); }
void dbPlaySound ( int iID, int iOffset ) { PlaySoundOffset(iID, iOffset); }
void dbLoopSound ( int iID ) { LoopSound(iID); }
void dbLoopSound ( int iID, int iStart ) { LoopSound(iID, iStart); }
void dbLoopSound ( int iID, int iStart, int iEnd ) { LoopSound(iID, iStart, iEnd); }
void dbLoopSound ( int iID, int iStart, int iEnd, int iInitialPos ) { LoopSound(iID, iStart, iEnd, iInitialPos); }

void dbStopSound ( int iID ) { StopSound(iID); }
void dbResumeSound ( int iID ) { ResumeSound(iID); }
void dbPauseSound ( int iID ) { PauseSound(iID); }

void dbSetSoundPan ( int iID, int iPan ) { SetSoundPan(iID, iPan); }
void dbSetSoundSpeed ( int iID, int iFrequency ) { SetSoundSpeed(iID, iFrequency); }
void dbSetSoundVolume ( int iID, int iVolume ) { SetSoundVolume(iID, iVolume); }

void dbRecordSound ( int iID ) { RecordSound(iID); }
void dbRecordSound ( int iID, int iCaptureDuration ) { RecordSound(iID, iCaptureDuration); }
void dbStopRecordingSound ( void ) { StopRecordingSound(); }
void dbSaveSound ( LPSTR szFilename, int iID ) { SaveSound(szFilename, iID); }

void dbLoad3DSound ( LPSTR szFilename, int iID ) { Load3DSound(szFilename, iID); }
void dbLoad3DSound ( LPSTR szFilename, int iID, int iSilentFail ) { Load3DSound(szFilename, iID, iSilentFail); }
void dbLoad3DSound ( LPSTR szFilename, int iID, int iSilentFail, int iGlobalSound ) { Load3DSound(szFilename, iID, iSilentFail, iGlobalSound); }
void dbPositionSound ( int iID, float fX, float fY, float fZ ) { PositionSound(iID, fX, fY, fZ); }
void dbPositionListener ( float fX, float fY, float fZ ) { PositionListener(fX, fY, fZ); }
void dbRotateListener ( float fX, float fY, float fZ ) { RotateListener(fX, fY, fZ); }
void dbScaleListener ( float fScale ) { ScaleListener(fScale); }
void dbSetEAX ( int iEffect ) { SetEAX(iEffect); }

int dbSoundExist ( int iID ) { return GetSoundExist(iID); }
int dbSoundType ( int iID ) { return GetSoundType(iID); }
int dbSoundPlaying ( int iID ) { return GetSoundPlaying(iID); }
int dbSoundLooping ( int iID ) { return GetSoundLooping(iID); }
int dbSoundPaused ( int iID ) { return GetSoundPaused(iID); }
int dbSoundPan ( int iID ) { return GetSoundPan(iID); }
int dbSoundSpeed ( int iID ) { return GetSoundSpeed(iID); }
int dbSoundVolume ( int iID ) { return GetSoundVolume(iID); }

float dbSoundPositionX ( int iID ) { DWORD d = GetSoundPositionXEx(iID); return *(float*)&d; }
float dbSoundPositionY ( int iID ) { DWORD d = GetSoundPositionYEx(iID); return *(float*)&d; }
float dbSoundPositionZ ( int iID ) { DWORD d = GetSoundPositionZEx(iID); return *(float*)&d; }
float dbListenerPositionX ( void ) { DWORD d = GetListenerPositionXEx(); return *(float*)&d; }
float dbListenerPositionY ( void ) { DWORD d = GetListenerPositionYEx(); return *(float*)&d; }
float dbListenerPositionZ ( void ) { DWORD d = GetListenerPositionZEx(); return *(float*)&d; }
float dbListenerAngleX ( void ) { DWORD d = GetListenerAngleXEx(); return *(float*)&d; }
float dbListenerAngleY ( void ) { DWORD d = GetListenerAngleYEx(); return *(float*)&d; }
float dbListenerAngleZ ( void ) { DWORD d = GetListenerAngleZEx(); return *(float*)&d; }

float dbGetSoundPositionX ( int iID ) { return GetSoundPositionX(iID); }
float dbGetSoundPositionY ( int iID ) { return GetSoundPositionY(iID); }
float dbGetSoundPositionZ ( int iID ) { return GetSoundPositionZ(iID); }
float dbGetListenerPositionX ( int /*iID*/ ) { return 0.0f; }
float dbGetListenerPositionY ( int /*iID*/ ) { return 0.0f; }
float dbGetListenerPositionZ ( int /*iID*/ ) { return 0.0f; }
float dbGetListenerAngleX ( int /*iID*/ ) { return 0.0f; }
float dbGetListenerAngleY ( int /*iID*/ ) { return 0.0f; }
float dbGetListenerAngleZ ( int /*iID*/ ) { return 0.0f; }

void dbGetSoundData ( int iID, DWORD* dwBitsPerSecond, DWORD* Frequency, DWORD* Duration, LPSTR* pData, DWORD* dwDataSize, bool bLockData, WAVEFORMATEX* wfx )
{
    GetSoundData(iID, dwBitsPerSecond, Frequency, Duration, pData, dwDataSize, bLockData, wfx);
}

void dbSetSoundData ( int iID, DWORD dwBitsPerSecond, DWORD Frequency, DWORD Duration, LPSTR pData, DWORD dwDataSize, WAVEFORMATEX wfx )
{
    SetSoundData(iID, dwBitsPerSecond, Frequency, Duration, pData, dwDataSize, wfx);
}

#endif
