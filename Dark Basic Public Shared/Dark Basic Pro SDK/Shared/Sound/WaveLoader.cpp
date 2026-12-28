#include "WaveLoader.h"

#include "ADPCMtoWAV.h"
#include "vorbis/codec.h"
#include "vorbis/vorbisfile.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

namespace {

constexpr uint64_t kMaxAudioFileBytes = 256ull * 1024ull * 1024ull;

// Standard KS format subtypes (avoids pulling ksmedia.h / dxguid.lib).
constexpr GUID kSubTypePcm = {
    0x00000001u, 0x0000u, 0x0010u,
    { 0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u }
};
constexpr GUID kSubTypeIeeeFloat = {
    0x00000003u, 0x0000u, 0x0010u,
    { 0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u }
};

struct HandleGuard {
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~HandleGuard() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }
};

static bool ReadWholeFile(const char* path, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (!path || path[0] == '\0') {
        return false;
    }

    HandleGuard guard{
        CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)
    };
    if (guard.handle == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(guard.handle, &fileSize) ||
        fileSize.QuadPart <= 0 ||
        static_cast<uint64_t>(fileSize.QuadPart) > kMaxAudioFileBytes) {
        return false;
    }

    const size_t totalSize = static_cast<size_t>(fileSize.QuadPart);
    outBytes.resize(totalSize);

    size_t offset = 0;
    while (offset < totalSize) {
        const DWORD chunk = static_cast<DWORD>(
            std::min<size_t>(totalSize - offset, 64u * 1024u * 1024u));
        DWORD bytesRead = 0;
        if (!ReadFile(guard.handle, outBytes.data() + offset, chunk, &bytesRead, nullptr) ||
            bytesRead == 0) {
            outBytes.clear();
            return false;
        }
        offset += bytesRead;
    }
    return true;
}

static bool HasOggExtension(const char* path) {
    if (!path) return false;
    const size_t len = std::strlen(path);
    if (len < 4) return false;
    return _strnicmp(path + len - 4, ".ogg", 4) == 0;
}

static bool ReadU32LE(const uint8_t* data, size_t size, size_t offset, uint32_t& out) {
    if (offset > size || size - offset < 4) return false;
    std::memcpy(&out, data + offset, 4);
    return true;
}

static bool ReadU16LE(const uint8_t* data, size_t size, size_t offset, uint16_t& out) {
    if (offset > size || size - offset < 2) return false;
    std::memcpy(&out, data + offset, 2);
    return true;
}

static bool IsValidCoreFormat(const WAVEFORMATEX& wfx) {
    if (wfx.nChannels < 1 || wfx.nChannels > 8) return false;
    if (wfx.nSamplesPerSec < 100 || wfx.nSamplesPerSec > 192000) return false;
    if (wfx.nBlockAlign == 0) return false;
    if (wfx.wBitsPerSample == 0 || (wfx.wBitsPerSample % 8) != 0) return false;
    return true;
}

static void NormalizeFormatRates(WAVEFORMATEX& wfx) {
    if (wfx.nChannels > 0 && wfx.wBitsPerSample > 0 && wfx.nBlockAlign == 0) {
        wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * (wfx.wBitsPerSample / 8));
    }
    if (wfx.nAvgBytesPerSec == 0 && wfx.nBlockAlign > 0) {
        wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    }
    wfx.cbSize = 0;
}

static std::shared_ptr<const PcmSoundData> BuildFromRawPcm(
    WAVEFORMATEX wfx,
    const uint8_t* data,
    size_t dataSize) {
    NormalizeFormatRates(wfx);
    if (!IsValidCoreFormat(wfx)) {
        return nullptr;
    }
    if (wfx.wFormatTag == WAVE_FORMAT_PCM) {
        if (wfx.wBitsPerSample != 8 && wfx.wBitsPerSample != 16 &&
            wfx.wBitsPerSample != 24 && wfx.wBitsPerSample != 32) {
            return nullptr;
        }
    } else if (wfx.wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        if (wfx.wBitsPerSample != 32) {
            return nullptr;
        }
    } else {
        return nullptr;
    }

    const size_t alignedSize = dataSize - (dataSize % wfx.nBlockAlign);
    if (alignedSize == 0 || !data) {
        return nullptr;
    }

    auto result = std::make_shared<PcmSoundData>();
    result->format = wfx;
    result->pcmBytes.assign(data, data + alignedSize);
    return result;
}

struct MemoryOggStream {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
};

static size_t OggMemRead(void* ptr, size_t size, size_t nmemb, void* datasource) {
    auto* stream = static_cast<MemoryOggStream*>(datasource);
    if (!stream || !ptr || size == 0 || nmemb == 0) return 0;
    if (stream->pos >= stream->size) return 0;

    const size_t remaining = stream->size - stream->pos;
    const size_t maxItems = remaining / size;
    const size_t count = std::min(nmemb, maxItems);
    const size_t bytes = count * size;
    if (bytes > 0) {
        std::memcpy(ptr, stream->data + stream->pos, bytes);
        stream->pos += bytes;
    }
    return count;
}

static int OggMemSeek(void* datasource, ogg_int64_t offset, int whence) {
    auto* stream = static_cast<MemoryOggStream*>(datasource);
    if (!stream) return -1;

    ogg_int64_t base = 0;
    if (whence == SEEK_SET) {
        base = 0;
    } else if (whence == SEEK_CUR) {
        base = static_cast<ogg_int64_t>(stream->pos);
    } else if (whence == SEEK_END) {
        base = static_cast<ogg_int64_t>(stream->size);
    } else {
        return -1;
    }

    const ogg_int64_t target = base + offset;
    if (target < 0 || target > static_cast<ogg_int64_t>(stream->size)) {
        return -1;
    }
    stream->pos = static_cast<size_t>(target);
    return 0;
}

static int OggMemClose(void*) {
    return 0;
}

static long OggMemTell(void* datasource) {
    auto* stream = static_cast<MemoryOggStream*>(datasource);
    if (!stream) return -1;
    if (stream->pos > static_cast<size_t>(std::numeric_limits<long>::max())) {
        return -1;
    }
    return static_cast<long>(stream->pos);
}

static std::shared_ptr<const PcmSoundData> ParseWavBytes(const std::vector<uint8_t>& fileBytes) {
    if (fileBytes.size() < 12) return nullptr;
    if (std::memcmp(fileBytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(fileBytes.data() + 8, "WAVE", 4) != 0) {
        return nullptr;
    }

    uint32_t riffSize = 0;
    if (!ReadU32LE(fileBytes.data(), fileBytes.size(), 4, riffSize)) {
        return nullptr;
    }
    const size_t parseLimit = std::min<size_t>(
        fileBytes.size(),
        (riffSize >= 4 && static_cast<uint64_t>(riffSize) + 8ull <= fileBytes.size())
            ? static_cast<size_t>(riffSize) + 8u
            : fileBytes.size());

    size_t fmtOffset = 0;
    size_t fmtSize = 0;
    size_t dataOffset = 0;
    size_t dataSize = 0;
    bool hasFmt = false;
    bool hasData = false;

    size_t cursor = 12;
    while (cursor + 8 <= parseLimit) {
        const uint8_t* chunkId = fileBytes.data() + cursor;
        uint32_t chunkSize = 0;
        if (!ReadU32LE(fileBytes.data(), parseLimit, cursor + 4, chunkSize)) {
            break;
        }
        const size_t payloadOffset = cursor + 8;
        if (payloadOffset > parseLimit) {
            break;
        }
        const size_t remaining = parseLimit - payloadOffset;
        const size_t clampedSize = std::min<size_t>(chunkSize, remaining);

        if (std::memcmp(chunkId, "fmt ", 4) == 0 && !hasFmt) {
            if (clampedSize < 16) return nullptr;
            fmtOffset = payloadOffset;
            fmtSize = clampedSize;
            hasFmt = true;
        } else if (std::memcmp(chunkId, "data", 4) == 0 && !hasData) {
            dataOffset = payloadOffset;
            dataSize = clampedSize;
            hasData = true;
        }

        if (hasFmt && hasData) {
            break;
        }

        const uint64_t padded = static_cast<uint64_t>(chunkSize) + (chunkSize & 1u);
        if (padded > static_cast<uint64_t>(parseLimit - payloadOffset)) {
            break;
        }
        cursor = payloadOffset + static_cast<size_t>(padded);
    }

    if (!hasFmt || !hasData || dataSize == 0) {
        return nullptr;
    }

    // Build a safe WAVEFORMATEX buffer preserving extra codec bytes for ACM.
    const size_t wfxAllocSize = std::max<size_t>(fmtSize, sizeof(WAVEFORMATEX));
    std::vector<uint8_t> fmtBuf(wfxAllocSize, 0);
    std::memcpy(fmtBuf.data(), fileBytes.data() + fmtOffset, fmtSize);
    auto* srcWfx = reinterpret_cast<WAVEFORMATEX*>(fmtBuf.data());

    // Ensure cbSize never claims more bytes than actually present in fmt chunk.
    if (fmtSize <= sizeof(WAVEFORMATEX)) {
        srcWfx->cbSize = 0;
    } else {
        const size_t maxExtra = fmtSize - sizeof(WAVEFORMATEX);
        if (srcWfx->cbSize > maxExtra) {
            srcWfx->cbSize = static_cast<WORD>(maxExtra);
        }
    }

    // Unwrap WAVE_FORMAT_EXTENSIBLE when subtype is standard PCM or IEEE float.
    if (srcWfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmtSize >= 40) {
        GUID subFormat{};
        std::memcpy(&subFormat, fileBytes.data() + fmtOffset + 24, sizeof(GUID));
        if (std::memcmp(&subFormat, &kSubTypePcm, sizeof(GUID)) == 0) {
            WAVEFORMATEX pcmWfx = *srcWfx;
            pcmWfx.wFormatTag = WAVE_FORMAT_PCM;
            return BuildFromRawPcm(pcmWfx, fileBytes.data() + dataOffset, dataSize);
        }
        if (std::memcmp(&subFormat, &kSubTypeIeeeFloat, sizeof(GUID)) == 0) {
            WAVEFORMATEX fltWfx = *srcWfx;
            fltWfx.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
            return BuildFromRawPcm(fltWfx, fileBytes.data() + dataOffset, dataSize);
        }
    }

    if (srcWfx->wFormatTag == WAVE_FORMAT_PCM ||
        srcWfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        return BuildFromRawPcm(*srcWfx, fileBytes.data() + dataOffset, dataSize);
    }

    // Compressed WAV (MS-ADPCM, IMA-ADPCM, etc.): decode via Windows ACM.
    WAVEFORMATEX dstWfx{};
    DWORD dstSize = 0;
    if (dataSize > static_cast<size_t>(std::numeric_limits<DWORD>::max())) {
        return nullptr;
    }
    LPBYTE decoded = WaveDecompress(
        const_cast<LPBYTE>(fileBytes.data() + dataOffset),
        srcWfx,
        static_cast<DWORD>(dataSize),
        &dstWfx,
        &dstSize);
    if (!decoded || dstSize == 0) {
        if (decoded) {
            std::free(decoded);
        }
        return nullptr;
    }
    auto result = BuildFromRawPcm(dstWfx, decoded, dstSize);
    std::free(decoded);
    return result;
}

} // namespace

std::shared_ptr<const PcmSoundData> LoadWavFile(const char* path) {
    try {
        std::vector<uint8_t> bytes;
        if (!ReadWholeFile(path, bytes)) {
            return nullptr;
        }
        return ParseWavBytes(bytes);
    } catch (...) {
        return nullptr;
    }
}

std::shared_ptr<const PcmSoundData> LoadOggFile(const char* path) {
    try {
        std::vector<uint8_t> bytes;
        if (!ReadWholeFile(path, bytes)) {
            return nullptr;
        }

        MemoryOggStream stream{ bytes.data(), bytes.size(), 0 };
        ov_callbacks callbacks{
            &OggMemRead,
            &OggMemSeek,
            &OggMemClose,
            &OggMemTell
        };

        OggVorbis_File vf{};
        if (ov_open_callbacks(&stream, &vf, nullptr, 0, callbacks) < 0) {
            return nullptr;
        }
        struct VorbisGuard {
            OggVorbis_File* file = nullptr;
            ~VorbisGuard() {
                if (file) ov_clear(file);
            }
        } guard{ &vf };

        vorbis_info* info = ov_info(&vf, -1);
        if (!info || info->channels < 1 || info->channels > 8 ||
            info->rate < 100 || info->rate > 192000) {
            return nullptr;
        }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = static_cast<WORD>(info->channels);
        wfx.nSamplesPerSec = static_cast<DWORD>(info->rate);
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * 2u);
        wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
        wfx.cbSize = 0;

        auto result = std::make_shared<PcmSoundData>();
        result->format = wfx;

        const ogg_int64_t totalFrames = ov_pcm_total(&vf, -1);
        if (totalFrames > 0) {
            const uint64_t reserveBytes =
                static_cast<uint64_t>(totalFrames) * wfx.nBlockAlign;
            if (reserveBytes <= kMaxAudioFileBytes) {
                result->pcmBytes.reserve(static_cast<size_t>(reserveBytes));
            }
        }

        char chunk[16384];
        int currentSection = 0;
        int holeRetries = 0;
        for (;;) {
            const long readBytes = ov_read(
                &vf, chunk, static_cast<int>(sizeof(chunk)), 0, 2, 1, &currentSection);
            if (readBytes == 0) {
                break;
            }
            if (readBytes == OV_HOLE) {
                if (++holeRetries > 16) return nullptr;
                continue;
            }
            if (readBytes < 0) {
                return nullptr;
            }
            holeRetries = 0;
            if (result->pcmBytes.size() + static_cast<size_t>(readBytes) > kMaxAudioFileBytes) {
                return nullptr;
            }
            result->pcmBytes.insert(
                result->pcmBytes.end(),
                reinterpret_cast<uint8_t*>(chunk),
                reinterpret_cast<uint8_t*>(chunk) + readBytes);
        }

        const size_t aligned = result->pcmBytes.size() -
                               (result->pcmBytes.size() % wfx.nBlockAlign);
        result->pcmBytes.resize(aligned);
        if (aligned == 0) {
            return nullptr;
        }
        return result;
    } catch (...) {
        return nullptr;
    }
}

std::shared_ptr<const PcmSoundData> LoadAudioFile(const char* path) {
    if (!path || path[0] == '\0') return nullptr;
    return HasOggExtension(path) ? LoadOggFile(path) : LoadWavFile(path);
}

std::shared_ptr<const PcmSoundData> LoadPcmFromMemory(
    const WAVEFORMATEX& wfx,
    const uint8_t* data,
    size_t dataSize) {
    try {
        if (!data || dataSize == 0) return nullptr;
        if (wfx.wFormatTag == WAVE_FORMAT_PCM ||
            wfx.wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            return BuildFromRawPcm(wfx, data, dataSize);
        }

        WAVEFORMATEX srcWfx = wfx;
        srcWfx.cbSize = 0;
        WAVEFORMATEX dstWfx{};
        DWORD dstSize = 0;
        if (dataSize > static_cast<size_t>(std::numeric_limits<DWORD>::max())) {
            return nullptr;
        }
        LPBYTE decoded = WaveDecompress(
            const_cast<LPBYTE>(data),
            &srcWfx,
            static_cast<DWORD>(dataSize),
            &dstWfx,
            &dstSize);
        if (!decoded || dstSize == 0) {
            if (decoded) std::free(decoded);
            return nullptr;
        }
        auto result = BuildFromRawPcm(dstWfx, decoded, dstSize);
        std::free(decoded);
        return result;
    } catch (...) {
        return nullptr;
    }
}

bool PcmSoundCache::BuildKey(const char* path, CacheKey& outKey) {
    if (!path || path[0] == '\0') return false;

    char fullPath[MAX_PATH] = {};
    const DWORD fullLen = GetFullPathNameA(path, MAX_PATH, fullPath, nullptr);
    if (fullLen == 0 || fullLen >= MAX_PATH) {
        return false;
    }

    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (!GetFileAttributesExA(fullPath, GetFileExInfoStandard, &attrs)) {
        return false;
    }
    if ((attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }

    outKey.canonicalPath.assign(fullPath, fullLen);
    std::transform(
        outKey.canonicalPath.begin(),
        outKey.canonicalPath.end(),
        outKey.canonicalPath.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    outKey.fileSize =
        (static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
    outKey.lastWriteTime =
        (static_cast<uint64_t>(attrs.ftLastWriteTime.dwHighDateTime) << 32) |
        attrs.ftLastWriteTime.dwLowDateTime;
    return outKey.fileSize > 0;
}

std::shared_ptr<const PcmSoundData> PcmSoundCache::LoadOrGet(const char* path) {
    try {
        CacheKey key{};
        if (!BuildKey(path, key)) {
            return nullptr;
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto it = m_entries.find(key);
            if (it != m_entries.end()) {
                if (auto existing = it->second.lock()) {
                    return existing;
                }
                m_entries.erase(it);
            }
        }

        auto loaded = LoadAudioFile(key.canonicalPath.c_str());
        if (!loaded) {
            return nullptr;
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_entries.size() >= 512) {
                for (auto it = m_entries.begin(); it != m_entries.end();) {
                    if (it->second.expired()) {
                        it = m_entries.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            m_entries[key] = loaded;
        }
        return loaded;
    } catch (...) {
        return nullptr;
    }
}

void PcmSoundCache::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
}
