#include "MemoryPE.h"
#include "MemoryPEImage.h"
#include "MemoryPEKey.h"
#include "SafeDLLLoading.h"
#include "VFSHooks.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Named detail namespace avoids collisions when dbp_compiler_lib enables UNITY_BUILD.
namespace dbp::memory_pe::registry_detail {

enum class ModuleState {
    Loading,
    Loaded,
    Failed,
    Unloading,
    Unloaded,
};

struct ReleaseNativeImport {
    void operator()(HMODULE module) const noexcept { ::FreeLibrary(module); }
};
using NativeImport = std::unique_ptr<std::remove_pointer_t<HMODULE>, ReleaseNativeImport>;

struct ModuleEntry {
    std::string key;
    std::string name;
    MappedImage image{};
    HMODULE moduleHandle = nullptr;
    ModuleState state = ModuleState::Loading;
    std::thread::id ownerThread{};
    std::thread::id unloadingThread{};
    std::size_t refCount = 0;
    bool initialized = false;
    std::vector<HMODULE> dependencies;
    std::vector<HMODULE> backEdgeTargets;
    // Every successful LoadLibraryEx owns one reference, even for duplicate
    // handles. Keep these separate from the VFS dependency graph.
    std::vector<NativeImport> nativeImports;
};

struct AcquireResult {
    HMODULE module = nullptr;
    bool ownsReference = false;
};

struct PendingSlot {
    AcquireResult existing{};
    std::shared_ptr<ModuleEntry> reserved;
};

std::mutex g_loaderMutex;
std::condition_variable g_loaderCv;
std::unordered_map<HMODULE, std::shared_ptr<ModuleEntry>> g_memoryModules;
std::unordered_map<std::string, std::shared_ptr<ModuleEntry>> g_modulesByKey;
std::vector<HMODULE> g_loadOrder;
std::unordered_set<std::thread::id> g_freeAllWaiters;

void EraseKeyIfMatchingLocked(const std::shared_ptr<ModuleEntry>& entry) {
    if (entry->key.empty()) {
        return;
    }
    const auto keyIt = g_modulesByKey.find(entry->key);
    if (keyIt != g_modulesByKey.end() && keyIt->second == entry) {
        g_modulesByKey.erase(keyIt);
    }
}

bool IsVisibleToThreadLocked(
    const ModuleEntry& entry,
    const std::thread::id thisThread) noexcept {
    if (entry.state == ModuleState::Loaded) {
        return true;
    }
    if (entry.state == ModuleState::Loading &&
        entry.ownerThread == thisThread) {
        return true;
    }
    return false;
}

void SafeInvokeDllMainDetach(const ModuleEntry& entry) noexcept {
    if (!entry.initialized ||
        entry.image.baseAddress == nullptr ||
        entry.image.ntHeaders == nullptr ||
        entry.image.ntHeaders->OptionalHeader.AddressOfEntryPoint == 0) {
        return;
    }
    using DllMainFn = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
    auto* pDllMain = reinterpret_cast<DllMainFn>(
        entry.image.baseAddress +
        entry.image.ntHeaders->OptionalHeader.AddressOfEntryPoint);
    try {
        pDllMain(entry.moduleHandle, DLL_PROCESS_DETACH, nullptr);
    } catch (...) {
        // Under /EHa this guards both C++ exceptions and SEH faults so
        // teardown always transitions out of Unloading and never calls std::terminate.
    }
}

void SafeInvokeDllMainAttach(
    const ModuleEntry& entry,
    bool& outSucceeded) noexcept {
    outSucceeded = false;
    if (entry.image.baseAddress == nullptr ||
        entry.image.ntHeaders == nullptr ||
        entry.image.ntHeaders->OptionalHeader.AddressOfEntryPoint == 0) {
        outSucceeded = true;
        return;
    }
    using DllMainFn = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
    auto* pDllMain = reinterpret_cast<DllMainFn>(
        entry.image.baseAddress +
        entry.image.ntHeaders->OptionalHeader.AddressOfEntryPoint);
    try {
        outSucceeded =
            pDllMain(entry.moduleHandle, DLL_PROCESS_ATTACH, nullptr) != FALSE;
    } catch (...) {
        outSucceeded = false;
    }
}

void CollectReachableHandlesLocked(
    const std::vector<std::shared_ptr<ModuleEntry>>& roots,
    std::unordered_set<HMODULE>& outHandles) {
    std::vector<HMODULE> stack;
    for (const auto& root : roots) {
        if (root->moduleHandle != nullptr &&
            outHandles.insert(root->moduleHandle).second) {
            stack.push_back(root->moduleHandle);
        }
        for (const HMODULE dep : root->dependencies) {
            if (dep != nullptr && outHandles.insert(dep).second) {
                stack.push_back(dep);
            }
        }
        for (const HMODULE target : root->backEdgeTargets) {
            if (target != nullptr && outHandles.insert(target).second) {
                stack.push_back(target);
            }
        }
    }

    while (!stack.empty()) {
        const HMODULE current = stack.back();
        stack.pop_back();
        const auto it = g_memoryModules.find(current);
        if (it == g_memoryModules.end()) {
            continue;
        }
        for (const HMODULE dep : it->second->dependencies) {
            if (dep != nullptr && outHandles.insert(dep).second) {
                stack.push_back(dep);
            }
        }
        for (const HMODULE target : it->second->backEdgeTargets) {
            if (target != nullptr && outHandles.insert(target).second) {
                stack.push_back(target);
            }
        }
    }
}

std::vector<std::shared_ptr<ModuleEntry>> CollectUnreachableLoadedBatchLocked(
    const HMODULE preferredFirst,
    const std::thread::id thisThread) {
    // Compute incoming owning dependency counts across all currently Loaded/Loading modules.
    std::unordered_map<HMODULE, std::size_t> ownedInDegree;
    std::vector<std::shared_ptr<ModuleEntry>> liveRoots;
    for (const auto& [handle, entry] : g_memoryModules) {
        (void)handle;
        if (entry->state == ModuleState::Loaded ||
            entry->state == ModuleState::Loading) {
            for (const HMODULE dep : entry->dependencies) {
                ++ownedInDegree[dep];
            }
        }
    }

    for (const auto& [handle, entry] : g_memoryModules) {
        (void)handle;
        if (entry->state == ModuleState::Loading) {
            liveRoots.push_back(entry);
            continue;
        }
        if (entry->state == ModuleState::Loaded) {
            const auto inIt = ownedInDegree.find(entry->moduleHandle);
            const std::size_t incoming =
                inIt != ownedInDegree.end() ? inIt->second : 0;
            if (entry->refCount > incoming) {
                liveRoots.push_back(entry);
            }
        }
    }

    std::unordered_set<HMODULE> reachable;
    CollectReachableHandlesLocked(liveRoots, reachable);

    std::vector<std::shared_ptr<ModuleEntry>> deadBatch;
    auto tryAddDead = [&](const std::shared_ptr<ModuleEntry>& entry) {
        if (entry->state == ModuleState::Loaded &&
            reachable.find(entry->moduleHandle) == reachable.end()) {
            entry->state = ModuleState::Unloading;
            entry->unloadingThread = thisThread;
            EraseKeyIfMatchingLocked(entry);
            deadBatch.push_back(entry);
        }
    };

    if (preferredFirst != nullptr) {
        const auto prefIt = g_memoryModules.find(preferredFirst);
        if (prefIt != g_memoryModules.end()) {
            tryAddDead(prefIt->second);
        }
    }
    for (auto it = g_loadOrder.rbegin(); it != g_loadOrder.rend(); ++it) {
        const auto modIt = g_memoryModules.find(*it);
        if (modIt != g_memoryModules.end()) {
            tryAddDead(modIt->second);
        }
    }
    for (const auto& [handle, entry] : g_memoryModules) {
        (void)handle;
        tryAddDead(entry);
    }

    // Decrement owning dependency counts immediately upon transitioning dead entries
    // from Loaded -> Unloading so remaining live modules keep exact refCounts.
    for (const auto& dead : deadBatch) {
        for (const HMODULE dep : dead->dependencies) {
            const auto depIt = g_memoryModules.find(dep);
            if (depIt != g_memoryModules.end() && depIt->second->refCount > 0) {
                --depIt->second->refCount;
            }
        }
    }
    return deadBatch;
}

void ReleaseModulesIterative(std::vector<HMODULE> worklist) {
    const auto thisThread = std::this_thread::get_id();
    while (!worklist.empty()) {
        std::vector<std::shared_ptr<ModuleEntry>> deadBatch;
        {
            std::lock_guard lock(g_loaderMutex);
            const HMODULE handle = worklist.back();
            worklist.pop_back();

            const auto it = g_memoryModules.find(handle);
            if (it == g_memoryModules.end()) {
                continue;
            }
            const auto& entry = it->second;
            if (entry->state != ModuleState::Loaded) {
                continue;
            }
            if (entry->refCount > 0) {
                --entry->refCount;
            }
            deadBatch = CollectUnreachableLoadedBatchLocked(handle, thisThread);
        }

        if (!deadBatch.empty()) {
            // Phase 1: detach all dead modules while all images in batch stay mapped.
            for (const auto& entry : deadBatch) {
                SafeInvokeDllMainDetach(*entry);
            }

            struct FreedImage {
                BYTE* baseAddress = nullptr;
                PRUNTIME_FUNCTION functionTable = nullptr;
            };
            std::vector<FreedImage> toFree;
            toFree.reserve(deadBatch.size());
            {
                std::lock_guard lock(g_loaderMutex);
                for (const auto& entry : deadBatch) {
                    g_memoryModules.erase(entry->moduleHandle);
                    std::erase(g_loadOrder, entry->moduleHandle);
                    entry->dependencies.clear();
                    entry->backEdgeTargets.clear();
                    toFree.push_back({
                        entry->image.baseAddress,
                        TakeRegisteredFunctionTable(entry->image),
                    });
                    entry->image.baseAddress = nullptr;
                    entry->image.ntHeaders = nullptr;
                    entry->state = ModuleState::Unloaded;
                }
            }
            for (const auto& item : toFree) {
                ReleaseImageResources(item.baseAddress, item.functionTable);
            }
            // FreeLibrary can run user code. Never call it under g_loaderMutex.
            for (const auto& entry : deadBatch) {
                entry->nativeImports.clear();
            }
            g_loaderCv.notify_all();
        }
    }
}

class ReservationGuard {
public:
    explicit ReservationGuard(std::shared_ptr<ModuleEntry> entry) noexcept
        : entry_(std::move(entry)) {}

    ReservationGuard(const ReservationGuard&) = delete;
    ReservationGuard& operator=(const ReservationGuard&) = delete;

    ~ReservationGuard() {
        Rollback();
    }

    [[nodiscard]] const std::shared_ptr<ModuleEntry>& Entry() const noexcept {
        return entry_;
    }

    void AddOwnedDependency(const HMODULE dep) {
        std::lock_guard lock(g_loaderMutex);
        entry_->dependencies.push_back(dep);
    }

    void AddBackEdgeTarget(const HMODULE target) {
        std::lock_guard lock(g_loaderMutex);
        entry_->backEdgeTargets.push_back(target);
    }

    HMODULE LoadNativeImport(const char* name) {
        NativeImport module(dbp::dll::LoadApplicationDLLA(name));
        if (!module) return nullptr;
        // The loading thread alone owns this list until Commit publishes it.
        entry_->nativeImports.push_back(std::move(module));
        return entry_->nativeImports.back().get();
    }

    void Commit(const bool initialized) {
        {
            std::lock_guard lock(g_loaderMutex);
            entry_->initialized = initialized;
            entry_->state = ModuleState::Loaded;
            g_loadOrder.push_back(entry_->moduleHandle);
        }
        committed_ = true;
        g_loaderCv.notify_all();
    }

private:
    void Rollback() noexcept {
        if (committed_ || !entry_) {
            return;
        }
        std::vector<HMODULE> depsToRelease;
        {
            std::lock_guard lock(g_loaderMutex);
            EraseKeyIfMatchingLocked(entry_);
            depsToRelease = std::move(entry_->dependencies);
            entry_->dependencies.clear();
            entry_->backEdgeTargets.clear();
            // Transition to Failed and notify immediately so waiting callers abort
            // without stalling, while keeping entry_ in g_memoryModules until
            // dependencies finish detaching.
            entry_->state = ModuleState::Failed;
        }
        g_loaderCv.notify_all();

        if (!depsToRelease.empty()) {
            // Detach dependencies in reverse order while the failed module stays mapped.
            std::reverse(depsToRelease.begin(), depsToRelease.end());
            ReleaseModulesIterative(std::move(depsToRelease));
        }

        BYTE* baseToFree = nullptr;
        PRUNTIME_FUNCTION funcTableToDelete = nullptr;
        {
            std::lock_guard lock(g_loaderMutex);
            if (entry_->moduleHandle != nullptr) {
                const auto modIt = g_memoryModules.find(entry_->moduleHandle);
                if (modIt != g_memoryModules.end() && modIt->second == entry_) {
                    g_memoryModules.erase(modIt);
                }
                std::erase(g_loadOrder, entry_->moduleHandle);
            }
            funcTableToDelete = TakeRegisteredFunctionTable(entry_->image);
            baseToFree = entry_->image.baseAddress;
            entry_->image.baseAddress = nullptr;
            entry_->image.ntHeaders = nullptr;
            entry_->moduleHandle = nullptr;
        }

        ReleaseImageResources(baseToFree, funcTableToDelete);
        entry_->nativeImports.clear();
        g_loaderCv.notify_all();
    }

    std::shared_ptr<ModuleEntry> entry_;
    bool committed_ = false;
};

[[nodiscard]] bool TryJoinExistingLocked(
    std::unique_lock<std::mutex>& lock,
    const std::string& key,
    AcquireResult& outResult,
    bool& outFailedWait) {
    outResult = {};
    outFailedWait = false;
    if (key.empty()) {
        return false;
    }

    const auto thisThread = std::this_thread::get_id();
    for (;;) {
        const auto it = g_modulesByKey.find(key);
        if (it == g_modulesByKey.end()) {
            return false;
        }

        const auto entry = it->second;
        switch (entry->state) {
            case ModuleState::Loaded:
                ++entry->refCount;
                outResult = {entry->moduleHandle, true};
                return true;

            case ModuleState::Loading:
                if (entry->ownerThread == thisThread) {
                    // Same-thread circular import or re-entrant DllMain load.
                    // Non-owning back-edge avoids refcount cycles and deadlocks.
                    outResult = {entry->moduleHandle, false};
                    return true;
                }
                g_loaderCv.wait(lock, [&entry] {
                    return entry->state != ModuleState::Loading;
                });
                if (entry->state == ModuleState::Failed) {
                    outFailedWait = true;
                    return false;
                }
                continue;

            case ModuleState::Unloading:
                g_loaderCv.wait(lock, [&entry] {
                    return entry->state != ModuleState::Unloading;
                });
                continue;

            case ModuleState::Failed:
            case ModuleState::Unloaded:
                return false;
        }
    }
}

[[nodiscard]] bool TryCheckExisting(
    const std::string& key,
    AcquireResult& outResult) {
    if (key.empty()) {
        return false;
    }
    std::unique_lock lock(g_loaderMutex);
    bool failedWait = false;
    if (TryJoinExistingLocked(lock, key, outResult, failedWait)) {
        return true;
    }
    if (failedWait) {
        outResult = {nullptr, false};
        return true;
    }
    return false;
}

[[nodiscard]] PendingSlot TryReserveOrJoin(
    const std::string& key,
    std::string_view name,
    bool& outFailedWait) {
    PendingSlot slot;
    outFailedWait = false;
    std::unique_lock lock(g_loaderMutex);
    if (TryJoinExistingLocked(lock, key, slot.existing, outFailedWait)) {
        return slot;
    }
    if (outFailedWait) {
        return slot;
    }

    auto entry = std::make_shared<ModuleEntry>();
    entry->key = key;
    entry->name = std::string(name);
    entry->state = ModuleState::Loading;
    entry->ownerThread = std::this_thread::get_id();
    entry->refCount = 1;
    if (!key.empty()) {
        g_modulesByKey.emplace(key, entry);
    }
    slot.reserved = std::move(entry);
    return slot;
}

AcquireResult AcquireFromVFS(std::string_view filename);

HMODULE ResolveImportModuleCallback(std::string_view dllName, void* context) {
    auto* guard = static_cast<ReservationGuard*>(context);
    const AcquireResult vfsImport = AcquireFromVFS(dllName);
    if (vfsImport.module != nullptr) {
        if (vfsImport.ownsReference) {
            guard->AddOwnedDependency(vfsImport.module);
        } else {
            guard->AddBackEdgeTarget(vfsImport.module);
        }
        return vfsImport.module;
    }
    const std::string nullTerminated(dllName);
    return guard->LoadNativeImport(nullTerminated.c_str());
}

[[nodiscard]] bool MapAndInitializeReserved(
    const std::shared_ptr<ModuleEntry>& entry,
    const char* data,
    std::size_t size,
    ReservationGuard& guard) {
    MappedImage mapped;
    if (!MapImageSectionsAndRelocations(data, size, mapped)) {
        return false;
    }

    // Publish handle before resolving imports so ReservationGuard owns cleanup
    // and same-thread circular imports can inspect exports.
    {
        std::lock_guard lock(g_loaderMutex);
        entry->image = mapped;
        entry->moduleHandle = reinterpret_cast<HMODULE>(mapped.baseAddress);
        g_memoryModules.emplace(entry->moduleHandle, entry);
    }

    const ImportCallbacks callbacks{
        &ResolveImportModuleCallback,
        &MemoryPE::IsMemoryModule,
        &MemoryPE::GetProcAddress,
        &guard,
    };
    if (!ResolveImageImports(entry->image, callbacks)) {
        return false;
    }
    if (!ApplyImageSectionProtections(entry->image)) {
        return false;
    }

    const auto* exceptionDir = GetImageDataDirectory(
        entry->image.ntHeaders, IMAGE_DIRECTORY_ENTRY_EXCEPTION);
    if (exceptionDir != nullptr && exceptionDir->Size > 0) {
        const DWORD imageSize = entry->image.ntHeaders->OptionalHeader.SizeOfImage;
        if (exceptionDir->VirtualAddress != 0 &&
            (exceptionDir->VirtualAddress > imageSize ||
             exceptionDir->Size > imageSize - exceptionDir->VirtualAddress)) {
            return false;
        }
        const bool registered = TryRegisterImageExceptionTable(entry->image);
        std::lock_guard lock(g_loaderMutex);
        entry->image.exceptionTableRegistered = registered;
    }

    char dbgBuf[512];
    std::snprintf(
        dbgBuf,
        sizeof(dbgBuf),
        "[MemoryPE] Loaded module '%s' at %p (Entry=%x, Size=%x)\n",
        entry->name.c_str(),
        entry->image.baseAddress,
        entry->image.ntHeaders->OptionalHeader.AddressOfEntryPoint,
        entry->image.ntHeaders->OptionalHeader.SizeOfImage);
    OutputDebugStringA(dbgBuf);

    // Invoke DllMain without holding g_loaderMutex to avoid re-entrancy deadlocks.
    bool attachSucceeded = false;
    SafeInvokeDllMainAttach(*entry, attachSucceeded);
    if (!attachSucceeded) {
        return false;
    }
    const bool initialized =
        entry->image.ntHeaders->OptionalHeader.AddressOfEntryPoint != 0;
    guard.Commit(initialized);
    return true;
}

AcquireResult AcquireFromVFS(std::string_view filename) {
    const std::string key = CanonicalModuleKey(filename);
    AcquireResult existing;
    if (TryCheckExisting(key, existing)) {
        return existing;
    }

    const auto opened = VFSRegistry::Open(filename);
    if (!opened) {
        return {};
    }
    const auto size = opened.value()->Size();
    if (size > (std::numeric_limits<std::size_t>::max)()) {
        return {};
    }

    // Reserve cache slot before reading bytes so concurrent callers do not duplicate I/O.
    bool failedWait = false;
    const PendingSlot slot = TryReserveOrJoin(key, filename, failedWait);
    if (!slot.reserved) {
        return failedWait ? AcquireResult{} : slot.existing;
    }

    ReservationGuard guard(slot.reserved);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::size_t totalRead = 0;
    while (totalRead < bytes.size()) {
        const auto read = opened.value()->Read(
            bytes.data() + totalRead,
            bytes.size() - totalRead);
        if (!read || read.value() == 0) {
            return {};
        }
        totalRead += read.value();
    }

    if (!MapAndInitializeReserved(
            slot.reserved,
            reinterpret_cast<const char*>(bytes.data()),
            bytes.size(),
            guard)) {
        return {};
    }
    return {slot.reserved->moduleHandle, true};
}

AcquireResult AcquireFromMemory(
    const char* data,
    std::size_t size,
    std::string_view name) {
    if (ValidatePeHeaders(data, size) == nullptr) {
        return {};
    }

    const std::string key = CanonicalModuleKey(name);
    AcquireResult existing;
    if (TryCheckExisting(key, existing)) {
        return existing;
    }

    bool failedWait = false;
    const PendingSlot slot = TryReserveOrJoin(key, name, failedWait);
    if (!slot.reserved) {
        return failedWait ? AcquireResult{} : slot.existing;
    }

    ReservationGuard guard(slot.reserved);
    if (!MapAndInitializeReserved(slot.reserved, data, size, guard)) {
        return {};
    }
    return {slot.reserved->moduleHandle, true};
}

[[nodiscard]] bool HasUnblockedOtherThreadActiveLocked(
    const std::thread::id thisThread) {
    auto isBlockingOtherThread = [&](const std::thread::id threadId) {
        return threadId != std::thread::id{} &&
            threadId != thisThread &&
            g_freeAllWaiters.find(threadId) == g_freeAllWaiters.end();
    };

    for (const auto& [key, entry] : g_modulesByKey) {
        (void)key;
        if (entry->state == ModuleState::Loading &&
            isBlockingOtherThread(entry->ownerThread)) {
            return true;
        }
        if (entry->state == ModuleState::Unloading &&
            isBlockingOtherThread(entry->unloadingThread)) {
            return true;
        }
    }
    for (const auto& [handle, entry] : g_memoryModules) {
        (void)handle;
        if (entry->state == ModuleState::Loading &&
            isBlockingOtherThread(entry->ownerThread)) {
            return true;
        }
        if (entry->state == ModuleState::Unloading &&
            isBlockingOtherThread(entry->unloadingThread)) {
            return true;
        }
    }
    return false;
}

class FreeAllWaiterScope {
public:
    explicit FreeAllWaiterScope(const std::thread::id thisThread)
        : threadId_(thisThread) {
        g_freeAllWaiters.insert(threadId_);
        g_loaderCv.notify_all();
    }

    FreeAllWaiterScope(const FreeAllWaiterScope&) = delete;
    FreeAllWaiterScope& operator=(const FreeAllWaiterScope&) = delete;

    ~FreeAllWaiterScope() {
        g_freeAllWaiters.erase(threadId_);
        g_loaderCv.notify_all();
    }

private:
    std::thread::id threadId_;
};

} // namespace dbp::memory_pe::registry_detail

HMODULE MemoryPE::LoadFromVFS(std::string_view filename) {
    return dbp::memory_pe::registry_detail::AcquireFromVFS(filename).module;
}

HMODULE MemoryPE::LoadFromMemory(
    const char* data,
    size_t size,
    std::string_view name) {
    return dbp::memory_pe::registry_detail::AcquireFromMemory(data, size, name).module;
}

bool MemoryPE::IsMemoryModule(HMODULE hModule) {
    const auto thisThread = std::this_thread::get_id();
    std::lock_guard lock(dbp::memory_pe::registry_detail::g_loaderMutex);
    const auto it = dbp::memory_pe::registry_detail::g_memoryModules.find(hModule);
    if (it == dbp::memory_pe::registry_detail::g_memoryModules.end()) {
        return false;
    }
    return dbp::memory_pe::registry_detail::IsVisibleToThreadLocked(
        *it->second, thisThread);
}

FARPROC MemoryPE::GetProcAddress(HMODULE hModule, LPCSTR lpProcName) {
    if (lpProcName == nullptr) {
        return nullptr;
    }

    const auto thisThread = std::this_thread::get_id();
    std::lock_guard lock(dbp::memory_pe::registry_detail::g_loaderMutex);
    const auto it = dbp::memory_pe::registry_detail::g_memoryModules.find(hModule);
    if (it == dbp::memory_pe::registry_detail::g_memoryModules.end()) {
        return nullptr;
    }
    if (!dbp::memory_pe::registry_detail::IsVisibleToThreadLocked(
            *it->second, thisThread)) {
        return nullptr;
    }
    return dbp::memory_pe::ResolveImageExport(it->second->image, lpProcName);
}

std::optional<MemoryPEAddressInfo> MemoryPE::InspectAddress(
    const void* const address) {
    std::lock_guard lock(dbp::memory_pe::registry_detail::g_loaderMutex);
    for (const auto& [module, ownedInfo] : dbp::memory_pe::registry_detail::g_memoryModules) {
        (void)module;
        if (auto info = dbp::memory_pe::InspectImageAddress(
                ownedInfo->image,
                ownedInfo->name,
                address)) {
            return info;
        }
    }
    return std::nullopt;
}

void MemoryPE::UnloadModule(HMODULE hModule) {
    if (hModule == nullptr) {
        return;
    }
    dbp::memory_pe::registry_detail::ReleaseModulesIterative({hModule});
}

void MemoryPE::FreeAll() {
    using namespace dbp::memory_pe::registry_detail;

    const auto thisThread = std::this_thread::get_id();
    std::vector<std::shared_ptr<ModuleEntry>> snapshot;
    {
        std::unique_lock lock(g_loaderMutex);
        // Mark this thread as waiting in FreeAll() so mutual DllMain->FreeAll()
        // calls across two threads break cleanly instead of deadlocking AB-BA.
        FreeAllWaiterScope waiterScope(thisThread);
        g_loaderCv.wait(lock, [thisThread] {
            return !HasUnblockedOtherThreadActiveLocked(thisThread);
        });

        // Protect all still-active Loading/Unloading entries and their transitive
        // dependencies (including back-edge targets) from being freed under DllMain.
        std::vector<std::shared_ptr<ModuleEntry>> activeRoots;
        for (const auto& [handle, entry] : g_memoryModules) {
            (void)handle;
            if (entry->state == ModuleState::Loading ||
                entry->state == ModuleState::Unloading) {
                activeRoots.push_back(entry);
            }
        }
        std::unordered_set<HMODULE> protectedHandles;
        CollectReachableHandlesLocked(activeRoots, protectedHandles);

        snapshot.reserve(g_memoryModules.size());
        auto markUnloading = [&](const std::shared_ptr<ModuleEntry>& entry) {
            if (entry->state == ModuleState::Loaded &&
                protectedHandles.find(entry->moduleHandle) ==
                    protectedHandles.end()) {
                entry->state = ModuleState::Unloading;
                entry->unloadingThread = thisThread;
                EraseKeyIfMatchingLocked(entry);
                snapshot.push_back(entry);
            }
        };

        // Snapshot in reverse load order so dependents detach before dependencies.
        for (auto it = g_loadOrder.rbegin(); it != g_loadOrder.rend(); ++it) {
            const auto modIt = g_memoryModules.find(*it);
            if (modIt != g_memoryModules.end()) {
                markUnloading(modIt->second);
            }
        }
        for (auto& [handle, entry] : g_memoryModules) {
            (void)handle;
            markUnloading(entry);
        }
        for (const auto& unloading : snapshot) {
            for (const HMODULE dep : unloading->dependencies) {
                const auto depIt = g_memoryModules.find(dep);
                if (depIt != g_memoryModules.end() &&
                    depIt->second->refCount > 0) {
                    --depIt->second->refCount;
                }
            }
        }
    }

    // Phase 1: detach all modules while every image remains mapped.
    for (const auto& entry : snapshot) {
        SafeInvokeDllMainDetach(*entry);
    }

    struct FreedImage {
        BYTE* baseAddress = nullptr;
        PRUNTIME_FUNCTION functionTable = nullptr;
    };
    std::vector<FreedImage> toFree;
    toFree.reserve(snapshot.size());
    {
        std::lock_guard lock(g_loaderMutex);
        for (const auto& entry : snapshot) {
            g_memoryModules.erase(entry->moduleHandle);
            std::erase(g_loadOrder, entry->moduleHandle);
            entry->dependencies.clear();
            entry->backEdgeTargets.clear();
            toFree.push_back({
                entry->image.baseAddress,
                dbp::memory_pe::TakeRegisteredFunctionTable(entry->image),
            });
            entry->image.baseAddress = nullptr;
            entry->image.ntHeaders = nullptr;
            entry->state = ModuleState::Unloaded;
        }
    }

    // Phase 2: release function tables and virtual memory outside g_loaderMutex.
    for (const auto& item : toFree) {
        dbp::memory_pe::ReleaseImageResources(
            item.baseAddress, item.functionTable);
    }
    for (const auto& entry : snapshot) {
        entry->nativeImports.clear();
    }
    g_loaderCv.notify_all();
}
