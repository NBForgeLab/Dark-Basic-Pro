#ifndef _DBP_SOUND_WAVE_LOADER_H_
#define _DBP_SOUND_WAVE_LOADER_H_

#include <windows.h>
#include <mmreg.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct PcmSoundData {
    WAVEFORMATEX format{};
    std::vector<uint8_t> pcmBytes;

    uint32_t frameCount() const noexcept {
        return (format.nBlockAlign > 0)
            ? static_cast<uint32_t>(pcmBytes.size() / format.nBlockAlign)
            : 0u;
    }

    uint32_t baseSampleRate() const noexcept {
        return format.nSamplesPerSec;
    }

    uint16_t channels() const noexcept {
        return format.nChannels;
    }

    uint32_t bitsPerSecond() const noexcept {
        return format.nAvgBytesPerSec * 8u;
    }

    uint32_t durationSeconds() const noexcept {
        return (format.nAvgBytesPerSec > 0)
            ? static_cast<uint32_t>(pcmBytes.size() / format.nAvgBytesPerSec)
            : 0u;
    }
};

// Loads a WAV file (PCM, IEEE float, WAVE_FORMAT_EXTENSIBLE, or ACM-compressed).
std::shared_ptr<const PcmSoundData> LoadWavFile(const char* path);

// Loads an OGG Vorbis file using in-memory vorbisfile callbacks.
std::shared_ptr<const PcmSoundData> LoadOggFile(const char* path);

// Loads either OGG or WAV depending on extension.
std::shared_ptr<const PcmSoundData> LoadAudioFile(const char* path);

// Builds immutable sound data directly from caller memory (for SetSoundData).
std::shared_ptr<const PcmSoundData> LoadPcmFromMemory(
    const WAVEFORMATEX& wfx,
    const uint8_t* data,
    size_t dataSize);

// Weak-reference cache keyed by canonical lowercase path, file size, and mtime.
// Unused entries release their PCM memory immediately when the last sound drops.
class PcmSoundCache {
public:
    std::shared_ptr<const PcmSoundData> LoadOrGet(const char* path);
    void Clear();

private:
    struct CacheKey {
        std::string canonicalPath;
        uint64_t fileSize = 0;
        uint64_t lastWriteTime = 0;

        bool operator==(const CacheKey& other) const noexcept {
            return fileSize == other.fileSize &&
                   lastWriteTime == other.lastWriteTime &&
                   canonicalPath == other.canonicalPath;
        }
    };

    struct CacheKeyHash {
        size_t operator()(const CacheKey& k) const noexcept {
            size_t h = std::hash<std::string>{}(k.canonicalPath);
            h ^= std::hash<uint64_t>{}(k.fileSize) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= std::hash<uint64_t>{}(k.lastWriteTime) + 0x9e3779b9u + (h << 6) + (h >> 2);
            return h;
        }
    };

    static bool BuildKey(const char* path, CacheKey& outKey);

    std::mutex m_mutex;
    std::unordered_map<CacheKey, std::weak_ptr<const PcmSoundData>, CacheKeyHash> m_entries;
};

#endif // _DBP_SOUND_WAVE_LOADER_H_
