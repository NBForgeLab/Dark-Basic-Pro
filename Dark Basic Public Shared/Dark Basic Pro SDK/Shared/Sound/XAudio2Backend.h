#ifndef _DBP_SOUND_XAUDIO2_BACKEND_H_
#define _DBP_SOUND_XAUDIO2_BACKEND_H_

#include <windows.h>
#include <mmreg.h>
#include <xaudio2.h>
#include <x3daudio.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

struct VoiceFormatKey {
    WORD wFormatTag = 0;
    WORD nChannels = 0;
    DWORD nSamplesPerSec = 0;
    WORD wBitsPerSample = 0;
    WORD nBlockAlign = 0;

    static VoiceFormatKey From(const WAVEFORMATEX& wfx) noexcept {
        return VoiceFormatKey{
            wfx.wFormatTag,
            wfx.nChannels,
            wfx.nSamplesPerSec,
            wfx.wBitsPerSample,
            wfx.nBlockAlign
        };
    }

    bool operator==(const VoiceFormatKey& other) const noexcept {
        return wFormatTag == other.wFormatTag &&
               nChannels == other.nChannels &&
               nSamplesPerSec == other.nSamplesPerSec &&
               wBitsPerSample == other.wBitsPerSample &&
               nBlockAlign == other.nBlockAlign;
    }
};

struct VoiceFormatKeyHash {
    size_t operator()(const VoiceFormatKey& k) const noexcept {
        uint64_t a = (static_cast<uint64_t>(k.wFormatTag) << 48) |
                     (static_cast<uint64_t>(k.nChannels) << 32) |
                     k.nSamplesPerSec;
        uint64_t b = (static_cast<uint64_t>(k.wBitsPerSample) << 16) |
                     k.nBlockAlign;
        return std::hash<uint64_t>{}(a ^ (b * 0x9e3779b97f4a7c15ull));
    }
};

class XAudio2Backend {
public:
    XAudio2Backend() = default;
    ~XAudio2Backend();

    XAudio2Backend(const XAudio2Backend&) = delete;
    XAudio2Backend& operator=(const XAudio2Backend&) = delete;

    bool Initialize(HWND hWnd);
    void Shutdown();

    bool GetExists() const noexcept { return m_exists; }
    uint32_t MasterChannels() const noexcept { return m_masterChannels; }
    uint64_t ListenerVersion() const noexcept { return m_listenerVersion; }

    IXAudio2SourceVoice* AcquireVoice(const WAVEFORMATEX& wfx);
    void RecycleVoice(const WAVEFORMATEX& wfx, IXAudio2SourceVoice* voice);
    void DestroyVoiceImmediate(IXAudio2SourceVoice* voice);

    void SetVoiceVolume(IXAudio2SourceVoice* voice, int volume, bool isDecibels);
    void SetVoiceSpeed(IXAudio2SourceVoice* voice, uint32_t baseSampleRate, int targetFreq);
    void ApplyPanMatrix(IXAudio2SourceVoice* voice, uint16_t srcChannels, int pan);
    void Apply3DMatrix(IXAudio2SourceVoice* voice, uint16_t srcChannels,
                       float x, float y, float z);

    void SetListenerPosition(float x, float y, float z);
    void SetListenerOrientationAngles(float degX, float degY, float degZ);
    void SetListenerScale(float scale);

    float ListenerScale() const noexcept { return m_listenerScale; }

    static float PercentVolumeToLinear(int volPercent) noexcept;
    static float DecibelVolumeToLinear(int millibels) noexcept;

private:
    static constexpr size_t kMaxPooledVoices = 64;

    bool m_exists = false;
    bool m_comInitializedByUs = false;
    DWORD m_comInitThreadId = 0;

    IXAudio2* m_xaudio2 = nullptr;
    IXAudio2MasteringVoice* m_masterVoice = nullptr;
    uint32_t m_masterChannels = 2;
    DWORD m_channelMask = SPEAKER_STEREO;

    X3DAUDIO_HANDLE m_x3dHandle{};
    X3DAUDIO_LISTENER m_listener{};
    float m_listenerScale = 1.0f;
    uint64_t m_listenerVersion = 1;

    std::unordered_map<VoiceFormatKey, std::vector<IXAudio2SourceVoice*>, VoiceFormatKeyHash> m_voicePool;
    size_t m_pooledVoiceCount = 0;
};

#endif // _DBP_SOUND_XAUDIO2_BACKEND_H_
