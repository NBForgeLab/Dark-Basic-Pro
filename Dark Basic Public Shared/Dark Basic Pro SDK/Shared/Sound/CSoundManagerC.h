#ifndef _CSOUNDMANAGER_H_
#define _CSOUNDMANAGER_H_

#include "CSoundDataC.h"

#include <functional>
#include <memory>
#include <unordered_map>

class CSDKSoundManager {
private:
    std::unordered_map<int, std::unique_ptr<sSoundData>> m_Sounds;

public:
    using ReleaseVoiceFn = std::function<void(sSoundData&)>;

    CSDKSoundManager() = default;
    ~CSDKSoundManager() = default;

    CSDKSoundManager(const CSDKSoundManager&) = delete;
    CSDKSoundManager& operator=(const CSDKSoundManager&) = delete;

    sSoundData* Create(int iID);
    bool Delete(int iID, const ReleaseVoiceFn& releaseVoice = nullptr);
    sSoundData* GetData(int iID);

    void Update();
    void ShutDown(const ReleaseVoiceFn& releaseVoice = nullptr);

    template <typename Fn>
    void ForEach(Fn&& fn) {
        for (auto& kv : m_Sounds) {
            if (kv.second) {
                fn(kv.first, *kv.second);
            }
        }
    }
};

#endif // _CSOUNDMANAGER_H_
