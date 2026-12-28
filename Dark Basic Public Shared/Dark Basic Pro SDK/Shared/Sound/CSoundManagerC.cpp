#include "CSoundManagerC.h"

#include <utility>

sSoundData* CSDKSoundManager::Create(int iID) {
    auto entry = std::make_unique<sSoundData>();
    sSoundData* raw = entry.get();
    m_Sounds[iID] = std::move(entry);
    return raw;
}

bool CSDKSoundManager::Delete(int iID, const ReleaseVoiceFn& releaseVoice) {
    auto it = m_Sounds.find(iID);
    if (it == m_Sounds.end()) {
        return false;
    }
    if (releaseVoice && it->second) {
        releaseVoice(*it->second);
    }
    m_Sounds.erase(it);
    return true;
}

sSoundData* CSDKSoundManager::GetData(int iID) {
    auto it = m_Sounds.find(iID);
    return (it != m_Sounds.end()) ? it->second.get() : nullptr;
}

void CSDKSoundManager::ShutDown(const ReleaseVoiceFn& releaseVoice) {
    if (releaseVoice) {
        for (auto& kv : m_Sounds) {
            if (kv.second) {
                releaseVoice(*kv.second);
            }
        }
    }
    m_Sounds.clear();
}

void CSDKSoundManager::Update() {
}
