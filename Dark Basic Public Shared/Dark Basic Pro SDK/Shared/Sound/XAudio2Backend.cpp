#include "XAudio2Backend.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

static Vec3 RotateX(Vec3 v, float rad) noexcept {
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    return Vec3{ v.x, v.y * c - v.z * s, v.y * s + v.z * c };
}

static Vec3 RotateY(Vec3 v, float rad) noexcept {
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    return Vec3{ v.x * c + v.z * s, v.y, -v.x * s + v.z * c };
}

static Vec3 RotateZ(Vec3 v, float rad) noexcept {
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    return Vec3{ v.x * c - v.y * s, v.x * s + v.y * c, v.z };
}

static Vec3 NormalizeOr(Vec3 v, Vec3 fallback) noexcept {
    const float lenSq = v.x * v.x + v.y * v.y + v.z * v.z;
    if (lenSq <= 1e-12f || !std::isfinite(lenSq)) {
        return fallback;
    }
    const float inv = 1.0f / std::sqrt(lenSq);
    return Vec3{ v.x * inv, v.y * inv, v.z * inv };
}

// Matches legacy CSoundC.cpp D3DX row-vector order: Rz(fZ) * Ry(fY) * Rx(fX).
static Vec3 TransformListenerVec(Vec3 v, float radX, float radY, float radZ, Vec3 fallback) noexcept {
    // D3DXMatrixRotation{X,Y,Z} use opposite sign convention on row vectors:
    // v * R_dx matches applying Rz, then Ry, then Rx with standard LH rows.
    v = RotateZ(v, radZ);
    v = RotateY(v, radY);
    v = RotateX(v, radX);
    return NormalizeOr(v, fallback);
}

} // namespace

XAudio2Backend::~XAudio2Backend() {
    Shutdown();
}

bool XAudio2Backend::Initialize(HWND /*hWnd*/) {
    Shutdown();

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (comHr == S_OK || comHr == S_FALSE) {
        m_comInitializedByUs = true;
        m_comInitThreadId = GetCurrentThreadId();
    } else if (comHr != RPC_E_CHANGED_MODE) {
        return false;
    }

    HRESULT hr = XAudio2Create(&m_xaudio2, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr) || !m_xaudio2) {
        Shutdown();
        return false;
    }

    hr = m_xaudio2->CreateMasteringVoice(&m_masterVoice);
    if (FAILED(hr) || !m_masterVoice) {
        Shutdown();
        return false;
    }

    XAUDIO2_VOICE_DETAILS details{};
    m_masterVoice->GetVoiceDetails(&details);
    m_masterChannels = (details.InputChannels > 0) ? details.InputChannels : 2u;

    DWORD mask = 0;
    if (SUCCEEDED(m_masterVoice->GetChannelMask(&mask)) && mask != 0) {
        m_channelMask = mask;
    } else {
        m_channelMask = SPEAKER_STEREO;
    }

    hr = X3DAudioInitialize(m_channelMask, X3DAUDIO_SPEED_OF_SOUND, m_x3dHandle);
    if (FAILED(hr)) {
        Shutdown();
        return false;
    }

    std::memset(&m_listener, 0, sizeof(m_listener));
    m_listener.OrientFront = X3DAUDIO_VECTOR{ 0.0f, 0.0f, 1.0f };
    m_listener.OrientTop = X3DAUDIO_VECTOR{ 0.0f, 1.0f, 0.0f };
    m_listener.Position = X3DAUDIO_VECTOR{ 0.0f, 0.0f, 0.0f };
    m_listener.Velocity = X3DAUDIO_VECTOR{ 0.0f, 0.0f, 0.0f };
    m_listenerScale = 1.0f;
    m_listenerVersion = 1;
    m_exists = true;
    return true;
}

void XAudio2Backend::Shutdown() {
    m_exists = false;

    for (auto& kv : m_voicePool) {
        for (IXAudio2SourceVoice* voice : kv.second) {
            if (voice) {
                voice->DestroyVoice();
            }
        }
    }
    m_voicePool.clear();
    m_pooledVoiceCount = 0;

    if (m_masterVoice) {
        m_masterVoice->DestroyVoice();
        m_masterVoice = nullptr;
    }

    if (m_xaudio2) {
        m_xaudio2->Release();
        m_xaudio2 = nullptr;
    }

    if (m_comInitializedByUs && GetCurrentThreadId() == m_comInitThreadId) {
        CoUninitialize();
    }
    m_comInitializedByUs = false;
    m_comInitThreadId = 0;
}

IXAudio2SourceVoice* XAudio2Backend::AcquireVoice(const WAVEFORMATEX& wfx) {
    if (!m_exists || !m_xaudio2 || !m_masterVoice) {
        return nullptr;
    }

    const VoiceFormatKey key = VoiceFormatKey::From(wfx);
    auto it = m_voicePool.find(key);
    if (it != m_voicePool.end() && !it->second.empty()) {
        IXAudio2SourceVoice* voice = it->second.back();
        it->second.pop_back();
        if (m_pooledVoiceCount > 0) {
            --m_pooledVoiceCount;
        }
        return voice;
    }

    WAVEFORMATEX createWfx = wfx;
    createWfx.cbSize = 0;
    IXAudio2SourceVoice* voice = nullptr;
    const HRESULT hr = m_xaudio2->CreateSourceVoice(
        &voice, &createWfx, 0, XAUDIO2_MAX_FREQ_RATIO);
    if (FAILED(hr) || !voice) {
        return nullptr;
    }
    return voice;
}

void XAudio2Backend::RecycleVoice(const WAVEFORMATEX& wfx, IXAudio2SourceVoice* voice) {
    if (!voice) return;

    voice->Stop(0);
    voice->FlushSourceBuffers();

    if (!m_exists || m_pooledVoiceCount >= kMaxPooledVoices) {
        voice->DestroyVoice();
        return;
    }

    const VoiceFormatKey key = VoiceFormatKey::From(wfx);
    try {
        m_voicePool[key].push_back(voice);
        ++m_pooledVoiceCount;
    } catch (...) {
        voice->DestroyVoice();
    }
}

void XAudio2Backend::DestroyVoiceImmediate(IXAudio2SourceVoice* voice) {
    if (voice) {
        voice->Stop(0);
        voice->FlushSourceBuffers();
        voice->DestroyVoice();
    }
}

float XAudio2Backend::PercentVolumeToLinear(int volPercent) noexcept {
    if (volPercent <= 0) return 0.0f;
    if (volPercent >= 100) return 1.0f;
    const float millibels = -9600.0f * (static_cast<float>(100 - volPercent) / 100.0f);
    return std::pow(10.0f, millibels / 2000.0f);
}

float XAudio2Backend::DecibelVolumeToLinear(int millibels) noexcept {
    if (millibels <= -10000) return 0.0f;
    if (millibels >= 0) return 1.0f;
    return std::pow(10.0f, static_cast<float>(millibels) / 2000.0f);
}

void XAudio2Backend::SetVoiceVolume(IXAudio2SourceVoice* voice, int volume, bool isDecibels) {
    if (!voice) return;
    const float gain = isDecibels
        ? DecibelVolumeToLinear(volume)
        : PercentVolumeToLinear(volume);
    voice->SetVolume(gain);
}

void XAudio2Backend::SetVoiceSpeed(IXAudio2SourceVoice* voice, uint32_t baseSampleRate, int targetFreq) {
    if (!voice || baseSampleRate == 0) return;
    const float ratio = std::clamp(
        static_cast<float>(targetFreq) / static_cast<float>(baseSampleRate),
        XAUDIO2_MIN_FREQ_RATIO,
        XAUDIO2_MAX_FREQ_RATIO);
    voice->SetFrequencyRatio(ratio);
}

void XAudio2Backend::ApplyPanMatrix(IXAudio2SourceVoice* voice, uint16_t srcChannels, int pan) {
    if (!voice || !m_masterVoice || srcChannels == 0 || m_masterChannels == 0) {
        return;
    }

    const int clampedPan = std::clamp(pan, -10000, 10000);
    const float leftGain = (clampedPan > 0)
        ? std::pow(10.0f, -static_cast<float>(clampedPan) / 2000.0f)
        : 1.0f;
    const float rightGain = (clampedPan < 0)
        ? std::pow(10.0f, static_cast<float>(clampedPan) / 2000.0f)
        : 1.0f;

    const size_t coeffCount = static_cast<size_t>(srcChannels) * m_masterChannels;
    float stackMatrix[64];
    std::vector<float> heapMatrix;
    float* matrix = stackMatrix;
    if (coeffCount > 64) {
        heapMatrix.assign(coeffCount, 0.0f);
        matrix = heapMatrix.data();
    } else {
        std::memset(stackMatrix, 0, coeffCount * sizeof(float));
    }

    // XAudio2 output matrix layout: matrix[dstChannel * srcChannels + srcChannel].
    if (srcChannels == 1) {
        matrix[0] = leftGain;
        if (m_masterChannels >= 2) {
            matrix[1] = rightGain;
        }
    } else {
        const uint32_t diag = std::min<uint32_t>(srcChannels, m_masterChannels);
        for (uint32_t ch = 0; ch < diag; ++ch) {
            const float gain = (ch == 0) ? leftGain : (ch == 1 ? rightGain : 1.0f);
            matrix[static_cast<size_t>(ch) * srcChannels + ch] = gain;
        }
    }

    voice->SetOutputMatrix(m_masterVoice, srcChannels, m_masterChannels, matrix);
}

void XAudio2Backend::Apply3DMatrix(IXAudio2SourceVoice* voice, uint16_t srcChannels,
                                   float x, float y, float z) {
    if (!voice || !m_masterVoice || srcChannels == 0 || m_masterChannels == 0) {
        return;
    }

    X3DAUDIO_EMITTER emitter{};
    emitter.OrientFront = X3DAUDIO_VECTOR{ 0.0f, 0.0f, 1.0f };
    emitter.OrientTop = X3DAUDIO_VECTOR{ 0.0f, 1.0f, 0.0f };
    emitter.Position = X3DAUDIO_VECTOR{ x, y, z };
    emitter.Velocity = X3DAUDIO_VECTOR{ 0.0f, 0.0f, 0.0f };
    emitter.ChannelCount = srcChannels;
    emitter.CurveDistanceScaler = std::max(0.001f, m_listenerScale);
    emitter.DopplerScaler = 0.0f;

    float stackAzimuths[8] = {};
    std::vector<float> heapAzimuths;
    if (srcChannels > 1) {
        float* azimuths = stackAzimuths;
        if (srcChannels > 8) {
            heapAzimuths.assign(srcChannels, 0.0f);
            azimuths = heapAzimuths.data();
        }
        if (srcChannels == 2) {
            azimuths[0] = -kPi * 0.25f;
            azimuths[1] = kPi * 0.25f;
        } else {
            for (uint16_t i = 0; i < srcChannels; ++i) {
                azimuths[i] = (2.0f * kPi * static_cast<float>(i)) /
                              static_cast<float>(srcChannels);
            }
        }
        emitter.ChannelRadius = 1.0f;
        emitter.pChannelAzimuths = azimuths;
    }

    const size_t coeffCount = static_cast<size_t>(srcChannels) * m_masterChannels;
    float stackMatrix[64];
    std::vector<float> heapMatrix;
    float* matrix = stackMatrix;
    if (coeffCount > 64) {
        heapMatrix.assign(coeffCount, 0.0f);
        matrix = heapMatrix.data();
    } else {
        std::memset(stackMatrix, 0, coeffCount * sizeof(float));
    }

    X3DAUDIO_DSP_SETTINGS dsp{};
    dsp.SrcChannelCount = srcChannels;
    dsp.DstChannelCount = m_masterChannels;
    dsp.pMatrixCoefficients = matrix;

    X3DAudioCalculate(m_x3dHandle, &m_listener, &emitter,
                      X3DAUDIO_CALCULATE_MATRIX, &dsp);
    voice->SetOutputMatrix(m_masterVoice, srcChannels, m_masterChannels, matrix);
}

void XAudio2Backend::SetListenerPosition(float x, float y, float z) {
    m_listener.Position = X3DAUDIO_VECTOR{ x, y, z };
    ++m_listenerVersion;
}

void XAudio2Backend::SetListenerOrientationAngles(float degX, float degY, float degZ) {
    const float rx = degX * kDegToRad;
    const float ry = degY * kDegToRad;
    const float rz = degZ * kDegToRad;
    const Vec3 front = TransformListenerVec(Vec3{ 0.0f, 0.0f, 1.0f }, rx, ry, rz, Vec3{ 0.0f, 0.0f, 1.0f });
    const Vec3 top = TransformListenerVec(Vec3{ 0.0f, 1.0f, 0.0f }, rx, ry, rz, Vec3{ 0.0f, 1.0f, 0.0f });
    m_listener.OrientFront = X3DAUDIO_VECTOR{ front.x, front.y, front.z };
    m_listener.OrientTop = X3DAUDIO_VECTOR{ top.x, top.y, top.z };
    ++m_listenerVersion;
}

void XAudio2Backend::SetListenerScale(float scale) {
    if (std::isfinite(scale) && scale > 0.0f) {
        m_listenerScale = scale;
        ++m_listenerVersion;
    }
}
