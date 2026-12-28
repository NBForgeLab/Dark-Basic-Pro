#ifndef _CSOUNDDATA_H_
#define _CSOUNDDATA_H_

#include <cstdint>
#include <memory>

struct IXAudio2SourceVoice;
struct PcmSoundData;

struct SoundVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct sSoundData {
    std::shared_ptr<const PcmSoundData> pcmData;
    IXAudio2SourceVoice*                pVoice = nullptr;

    bool        b3D = false;
    bool        bPlaying = false;
    bool        bLoop = false;
    bool        bPause = false;
    bool        bRecorded = false;
    bool        bVolumeIsDb = false;
    bool        bSpatialDirty = true;

    int         iVolume = 100;
    int         iPan = 0;
    int         iFrequency = 22050;
    int         iLoopStartPos = -1;
    int         iLoopEndPos = -1;

    uint64_t    uAppliedListenerVersion = 0;
    SoundVec3   vecPosition{};
    SoundVec3   vecLast{};
};

#endif // _CSOUNDDATA_H_
