#include "MemoryPE.h"
#include "VFSHooks.h"
#include "SafeDLLLoading.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// Named detail namespace avoids collisions when dbp_compiler_lib enables UNITY_BUILD.
namespace memory_pe_detail {

enum class ModuleState {
    Loading,
    Loaded,
    Failed,
    Unloading,
    Unloaded,
};

struct ModuleEntry {
    std::string key;
    std::string name;
    BYTE* baseAddress = nullptr;
    IMAGE_NT_HEADERS* ntHeaders = nullptr;
    HMODULE moduleHandle = nullptr;
    ModuleState state = ModuleState::Loading;
    std::thread::id ownerThread{};
    std::size_t refCount = 0;
    bool initialized = false;
    bool exceptionTableRegistered = false;
    std::vector<HMODULE> dependencies;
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

[[nodiscard]] std::string AsciiLower(std::string_view value) {
    std::string result(value);
    std::transform(
        result.begin(),
        result.end(),
        result.begin(),
        [](const unsigned char ch) {
            if (ch >= 'A' && ch <= 'Z') {
                return static_cast<char>(ch + ('a' - 'A'));
            }
            return static_cast<char>(ch);
        });
    return result;
}

[[nodiscard]] bool IsAllAscii(std::string_view value) {
    return std::all_of(
        value.begin(),
        value.end(),
        [](const unsigned char ch) { return ch < 0x80U; });
}

[[nodiscard]] std::string CanonicalModuleKey(std::string_view name) {
    const auto sep = name.find_last_of("\\/");
    const std::string_view basename =
        sep == std::string_view::npos ? name : name.substr(sep + 1);
    if (basename.empty() || basename == "." || basename == "..") {
        return {};
    }
    if (IsAllAscii(basename)) {
        return AsciiLower(basename);
    }
    if (basename.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return AsciiLower(basename);
    }

    const int inputLen = static_cast<int>(basename.size());
    const int wideLen = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, basename.data(), inputLen, nullptr, 0);
    if (wideLen <= 0) {
        return AsciiLower(basename);
    }
    std::wstring wide(static_cast<std::size_t>(wideLen), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8,
            MB_ERR_INVALID_CHARS,
            basename.data(),
            inputLen,
            wide.data(),
            wideLen) != wideLen) {
        return AsciiLower(basename);
    }

    const int nfcLen = NormalizeString(
        NormalizationC, wide.data(), wideLen, nullptr, 0);
    if (nfcLen <= 0) {
        return AsciiLower(basename);
    }
    std::wstring nfc(static_cast<std::size_t>(nfcLen), L'\0');
    const int nfcWritten = NormalizeString(
        NormalizationC, wide.data(), wideLen, nfc.data(), nfcLen);
    if (nfcWritten <= 0 || nfcWritten > nfcLen) {
        return AsciiLower(basename);
    }
    nfc.resize(static_cast<std::size_t>(nfcWritten));

    const int lowerLen = LCMapStringEx(
        LOCALE_NAME_INVARIANT,
        LCMAP_LOWERCASE,
        nfc.data(),
        static_cast<int>(nfc.size()),
        nullptr,
        0,
        nullptr,
        nullptr,
        0);
    if (lowerLen <= 0) {
        return AsciiLower(basename);
    }
    std::wstring lowered(static_cast<std::size_t>(lowerLen), L'\0');
    if (LCMapStringEx(
            LOCALE_NAME_INVARIANT,
            LCMAP_LOWERCASE,
            nfc.data(),
            static_cast<int>(nfc.size()),
            lowered.data(),
            lowerLen,
            nullptr,
            nullptr,
            0) != lowerLen) {
        return AsciiLower(basename);
    }

    const int utf8Len = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        lowered.data(),
        lowerLen,
        nullptr,
        0,
        nullptr,
        nullptr);
    if (utf8Len <= 0) {
        return AsciiLower(basename);
    }
    std::string utf8(static_cast<std::size_t>(utf8Len), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            lowered.data(),
            lowerLen,
            utf8.data(),
            utf8Len,
            nullptr,
            nullptr) != utf8Len) {
        return AsciiLower(basename);
    }
    return utf8;
}

[[nodiscard]] const IMAGE_NT_HEADERS* ValidatePeHeaders(
    const char* data,
    std::size_t size) {
    if (data == nullptr || size < sizeof(IMAGE_DOS_HEADER)) {
        return nullptr;
    }

    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);
    if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE) {
        return nullptr;
    }
    if (dosHeader->e_lfanew < 0 ||
        static_cast<std::size_t>(dosHeader->e_lfanew) >
            size - sizeof(IMAGE_NT_HEADERS)) {
        return nullptr;
    }

    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        data + dosHeader->e_lfanew);
    if (ntHeaders->Signature != IMAGE_NT_SIGNATURE) {
        return nullptr;
    }

    // Native x64 loader: only 64-bit PE images are mappable.
    if (ntHeaders->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        ntHeaders->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return nullptr;
    }

    if (ntHeaders->OptionalHeader.SizeOfImage == 0) {
        return nullptr;
    }
    if (ntHeaders->OptionalHeader.SizeOfHeaders > size) {
        return nullptr;
    }
    if (ntHeaders->OptionalHeader.SizeOfHeaders <
        sizeof(IMAGE_DOS_HEADER) + sizeof(IMAGE_NT_HEADERS)) {
        return nullptr;
    }
    if (ntHeaders->FileHeader.NumberOfSections > 96) {
        return nullptr;
    }

    const std::size_t sectionTableOffset =
        static_cast<std::size_t>(dosHeader->e_lfanew) +
        sizeof(IMAGE_NT_HEADERS);
    const std::size_t sectionTableSize =
        static_cast<std::size_t>(ntHeaders->FileHeader.NumberOfSections) *
        sizeof(IMAGE_SECTION_HEADER);
    if (sectionTableOffset > ntHeaders->OptionalHeader.SizeOfHeaders ||
        sectionTableSize >
            ntHeaders->OptionalHeader.SizeOfHeaders - sectionTableOffset) {
        return nullptr;
    }
    return ntHeaders;
}

[[nodiscard]] PRUNTIME_FUNCTION GetRegisteredFunctionTableLocked(
    ModuleEntry& entry) {
#ifdef _WIN64
    if (!entry.exceptionTableRegistered || entry.ntHeaders == nullptr) {
        return nullptr;
    }
    const auto& exceptionDir =
        entry.ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    entry.exceptionTableRegistered = false;
    return reinterpret_cast<PRUNTIME_FUNCTION>(
        entry.baseAddress + exceptionDir.VirtualAddress);
#else
    (void)entry;
    return nullptr;
#endif
}

void ReleaseModulesIterative(std::vector<HMODULE> worklist) {
    while (!worklist.empty()) {
        std::shared_ptr<ModuleEntry> toUnload;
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
            if (entry->refCount > 0) {
                continue;
            }

            entry->state = ModuleState::Unloading;
            if (!entry->key.empty()) {
                const auto keyIt = g_modulesByKey.find(entry->key);
                if (keyIt != g_modulesByKey.end() && keyIt->second == entry) {
                    g_modulesByKey.erase(keyIt);
                }
            }
            toUnload = entry;
        }

        // Detach outside g_loaderMutex so DllMain may safely inspect or load modules.
        if (toUnload->initialized &&
            toUnload->ntHeaders != nullptr &&
            toUnload->ntHeaders->OptionalHeader.AddressOfEntryPoint != 0) {
            using DllMainFn = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
            auto* pDllMain = reinterpret_cast<DllMainFn>(
                toUnload->baseAddress +
                toUnload->ntHeaders->OptionalHeader.AddressOfEntryPoint);
            pDllMain(toUnload->moduleHandle, DLL_PROCESS_DETACH, nullptr);
        }

        std::vector<HMODULE> deps;
        BYTE* baseToFree = nullptr;
        PRUNTIME_FUNCTION funcTableToDelete = nullptr;
        {
            std::lock_guard lock(g_loaderMutex);
            g_memoryModules.erase(toUnload->moduleHandle);
            std::erase(g_loadOrder, toUnload->moduleHandle);
            deps = std::move(toUnload->dependencies);
            toUnload->dependencies.clear();
            funcTableToDelete = GetRegisteredFunctionTableLocked(*toUnload);
            baseToFree = toUnload->baseAddress;
            toUnload->baseAddress = nullptr;
            toUnload->ntHeaders = nullptr;
            toUnload->state = ModuleState::Unloaded;
        }

#ifdef _WIN64
        if (funcTableToDelete != nullptr) {
            RtlDeleteFunctionTable(funcTableToDelete);
        }
#endif
        if (baseToFree != nullptr) {
            VirtualFree(baseToFree, 0, MEM_RELEASE);
        }
        g_loaderCv.notify_all();

        // Push in forward order so pop_back() releases dependencies in reverse order.
        for (const HMODULE dep : deps) {
            worklist.push_back(dep);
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

    std::vector<HMODULE>& Dependencies() noexcept {
        return dependencies_;
    }

    void Commit(const bool initialized) {
        {
            std::lock_guard lock(g_loaderMutex);
            entry_->initialized = initialized;
            entry_->dependencies = std::move(dependencies_);
            dependencies_.clear();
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
        BYTE* baseToFree = nullptr;
        PRUNTIME_FUNCTION funcTableToDelete = nullptr;
        std::vector<HMODULE> depsToRelease = std::move(dependencies_);
        dependencies_.clear();
        {
            std::lock_guard lock(g_loaderMutex);
            if (!entry_->key.empty()) {
                const auto keyIt = g_modulesByKey.find(entry_->key);
                if (keyIt != g_modulesByKey.end() && keyIt->second == entry_) {
                    g_modulesByKey.erase(keyIt);
                }
            }
            if (entry_->moduleHandle != nullptr) {
                const auto modIt = g_memoryModules.find(entry_->moduleHandle);
                if (modIt != g_memoryModules.end() && modIt->second == entry_) {
                    g_memoryModules.erase(modIt);
                }
                std::erase(g_loadOrder, entry_->moduleHandle);
            }
            funcTableToDelete = GetRegisteredFunctionTableLocked(*entry_);
            baseToFree = entry_->baseAddress;
            entry_->baseAddress = nullptr;
            entry_->ntHeaders = nullptr;
            entry_->moduleHandle = nullptr;
            entry_->state = ModuleState::Failed;
        }

#ifdef _WIN64
        if (funcTableToDelete != nullptr) {
            RtlDeleteFunctionTable(funcTableToDelete);
        }
#endif
        if (baseToFree != nullptr) {
            VirtualFree(baseToFree, 0, MEM_RELEASE);
        }
        if (!depsToRelease.empty()) {
            ReleaseModulesIterative(std::move(depsToRelease));
        }
        g_loaderCv.notify_all();
    }

    std::shared_ptr<ModuleEntry> entry_;
    std::vector<HMODULE> dependencies_;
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
    const bool joined =
        TryJoinExistingLocked(lock, key, outResult, failedWait);
    if (joined) {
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

[[nodiscard]] bool MapAndInitializeReserved(
    const std::shared_ptr<ModuleEntry>& entry,
    const char* data,
    std::size_t size,
    ReservationGuard& guard) {
    if (ValidatePeHeaders(data, size) == nullptr) {
        return false;
    }

    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);
    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        data + dosHeader->e_lfanew);

    BYTE* baseAddress = static_cast<BYTE*>(VirtualAlloc(
        nullptr,
        ntHeaders->OptionalHeader.SizeOfImage,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE));
    if (baseAddress == nullptr) {
        return false;
    }

    // Store mapping on entry before importing so ReservationGuard owns VirtualFree.
    entry->baseAddress = baseAddress;
    std::memcpy(baseAddress, data, ntHeaders->OptionalHeader.SizeOfHeaders);

    auto* destNtHeaders = reinterpret_cast<IMAGE_NT_HEADERS*>(
        baseAddress + dosHeader->e_lfanew);
    entry->ntHeaders = destNtHeaders;
    entry->moduleHandle = reinterpret_cast<HMODULE>(baseAddress);

    const DWORD imageSize = destNtHeaders->OptionalHeader.SizeOfImage;

    // Copy sections
    IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(destNtHeaders);
    for (WORD i = 0; i < destNtHeaders->FileHeader.NumberOfSections; ++i, ++section) {
        if (section->SizeOfRawData == 0) {
            continue;
        }
        if (section->PointerToRawData > size ||
            section->SizeOfRawData > size - section->PointerToRawData) {
            return false;
        }
        if (section->VirtualAddress > imageSize ||
            section->SizeOfRawData > imageSize - section->VirtualAddress) {
            return false;
        }
        std::memcpy(
            baseAddress + section->VirtualAddress,
            data + section->PointerToRawData,
            section->SizeOfRawData);
    }

    // Apply base relocations
    const auto& relocDir =
        destNtHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (relocDir.Size > 0) {
        if (relocDir.VirtualAddress > imageSize ||
            relocDir.Size > imageSize - relocDir.VirtualAddress) {
            return false;
        }
        const auto delta = static_cast<std::uintptr_t>(
            reinterpret_cast<std::uintptr_t>(baseAddress) -
            static_cast<std::uintptr_t>(destNtHeaders->OptionalHeader.ImageBase));
        if (delta != 0) {
            auto* reloc = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
                baseAddress + relocDir.VirtualAddress);
            std::size_t parsedBytes = 0;
            while (parsedBytes + sizeof(IMAGE_BASE_RELOCATION) <= relocDir.Size &&
                   reloc->VirtualAddress != 0) {
                const DWORD sizeOfBlock = reloc->SizeOfBlock;
                if (sizeOfBlock < sizeof(IMAGE_BASE_RELOCATION) ||
                    sizeOfBlock > relocDir.Size - parsedBytes) {
                    return false;
                }
                const auto* relInfo = reinterpret_cast<const WORD*>(
                    reinterpret_cast<const BYTE*>(reloc) +
                    sizeof(IMAGE_BASE_RELOCATION));
                const DWORD count =
                    (sizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
                for (DWORD i = 0; i < count; ++i) {
                    const WORD type = static_cast<WORD>(relInfo[i] >> 12);
                    const WORD offset = static_cast<WORD>(relInfo[i] & 0x0FFFU);
                    if (type == IMAGE_REL_BASED_HIGHLOW) {
                        const DWORD rva = reloc->VirtualAddress + offset;
                        if (rva > imageSize || imageSize - rva < sizeof(DWORD)) {
                            return false;
                        }
                        auto* patchAddr = reinterpret_cast<DWORD*>(baseAddress + rva);
                        *patchAddr += static_cast<DWORD>(delta);
                    } else if (type == IMAGE_REL_BASED_DIR64) {
                        const DWORD rva = reloc->VirtualAddress + offset;
                        if (rva > imageSize || imageSize - rva < sizeof(std::uintptr_t)) {
                            return false;
                        }
                        auto* patchAddr = reinterpret_cast<std::uintptr_t*>(baseAddress + rva);
                        *patchAddr += delta;
                    }
                }
                parsedBytes += sizeOfBlock;
                reloc = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
                    reinterpret_cast<BYTE*>(reloc) + sizeOfBlock);
            }
        }
    }

    // Publish handle before resolving imports so same-thread cycles can resolve exports.
    {
        std::lock_guard lock(g_loaderMutex);
        g_memoryModules.emplace(entry->moduleHandle, entry);
    }

    // Resolve imports
    const auto& importDir =
        destNtHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importDir.Size > 0) {
        if (importDir.VirtualAddress > imageSize ||
            importDir.Size > imageSize - importDir.VirtualAddress) {
            return false;
        }
        auto* importDesc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
            baseAddress + importDir.VirtualAddress);
        std::size_t parsedDescBytes = 0;
        while (parsedDescBytes + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= importDir.Size &&
               importDesc->Name != 0) {
            if (importDesc->Name >= imageSize) {
                return false;
            }
            const char* dllName = reinterpret_cast<const char*>(
                baseAddress + importDesc->Name);
            const std::size_t maxDllNameLen = imageSize - importDesc->Name;
            std::size_t dllNameLen = 0;
            while (dllNameLen < maxDllNameLen && dllName[dllNameLen] != '\0') {
                ++dllNameLen;
            }
            if (dllNameLen == maxDllNameLen) {
                return false;
            }

            const AcquireResult vfsImport = AcquireFromVFS(
                std::string_view(dllName, dllNameLen));
            HMODULE hImport = vfsImport.module;
            if (vfsImport.ownsReference) {
                guard.Dependencies().push_back(hImport);
            }
            if (hImport == nullptr) {
                hImport = dbp::dll::LoadApplicationDLLA(dllName);
            }
            if (hImport == nullptr) {
                return false;
            }

            if (importDesc->FirstThunk >= imageSize) {
                return false;
            }
            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
                baseAddress + importDesc->FirstThunk);
            const DWORD origRva = importDesc->OriginalFirstThunk != 0
                ? importDesc->OriginalFirstThunk
                : importDesc->FirstThunk;
            if (origRva >= imageSize) {
                return false;
            }
            auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
                baseAddress + origRva);

            const bool importIsMemoryModule = MemoryPE::IsMemoryModule(hImport);
            while (origThunk->u1.AddressOfData != 0) {
                FARPROC proc = nullptr;
                if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) {
                    const auto ordinal = reinterpret_cast<LPCSTR>(
                        IMAGE_ORDINAL(origThunk->u1.Ordinal));
                    proc = importIsMemoryModule
                        ? MemoryPE::GetProcAddress(hImport, ordinal)
                        : ::GetProcAddress(hImport, ordinal);
                } else {
                    if (origThunk->u1.AddressOfData >= imageSize) {
                        return false;
                    }
                    const auto* importName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                        baseAddress + origThunk->u1.AddressOfData);
                    const char* funcName = reinterpret_cast<const char*>(importName->Name);

                    // IAT Redirection / Hook Interception for memory loaded modules
                    if (std::strcmp(funcName, "CreateFileW") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_CreateFileW);
                    } else if (std::strcmp(funcName, "CreateFileA") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_CreateFileA);
                    } else if (std::strcmp(funcName, "ReadFile") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_ReadFile);
                    } else if (std::strcmp(funcName, "GetFileSize") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_GetFileSize);
                    } else if (std::strcmp(funcName, "SetFilePointer") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_SetFilePointer);
                    } else if (std::strcmp(funcName, "SetFilePointerEx") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_SetFilePointerEx);
                    } else if (std::strcmp(funcName, "CloseHandle") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_CloseHandle);
                    } else if (std::strcmp(funcName, "GetProcAddress") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_GetProcAddress);
                    } else if (std::strcmp(funcName, "LoadLibraryA") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_LoadLibraryA);
                    } else if (std::strcmp(funcName, "LoadLibraryW") == 0) {
                        proc = reinterpret_cast<FARPROC>(Hook_LoadLibraryW);
                    }

                    if (proc == nullptr) {
                        proc = importIsMemoryModule
                            ? MemoryPE::GetProcAddress(hImport, funcName)
                            : ::GetProcAddress(hImport, funcName);
                    }
                }

                if (proc == nullptr) {
                    return false;
                }

                thunk->u1.Function = reinterpret_cast<DWORD_PTR>(proc);
                ++thunk;
                ++origThunk;
            }
            ++importDesc;
            parsedDescBytes += sizeof(IMAGE_IMPORT_DESCRIPTOR);
        }
    }

    // Apply dynamic section permissions (W^X & DEP protection)
    {
        DWORD oldProtect = 0;
        VirtualProtect(
            baseAddress,
            destNtHeaders->OptionalHeader.SizeOfHeaders,
            PAGE_READONLY,
            &oldProtect);

        IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(destNtHeaders);
        for (WORD i = 0; i < destNtHeaders->FileHeader.NumberOfSections; ++i, ++sec) {
            const DWORD mappedSize = (std::max)(
                sec->Misc.VirtualSize, sec->SizeOfRawData);
            if (mappedSize == 0U) {
                continue;
            }
            if (sec->VirtualAddress > imageSize ||
                mappedSize > imageSize - sec->VirtualAddress) {
                return false;
            }

            DWORD protect = PAGE_NOACCESS;
            const bool isExecutable = (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
            const bool isReadable = (sec->Characteristics & IMAGE_SCN_MEM_READ) != 0;
            const bool isWritable = (sec->Characteristics & IMAGE_SCN_MEM_WRITE) != 0;

            if (isExecutable) {
                if (isWritable) {
                    protect = PAGE_EXECUTE_READWRITE;
                } else if (isReadable) {
                    protect = PAGE_EXECUTE_READ;
                } else {
                    protect = PAGE_EXECUTE;
                }
            } else {
                if (isWritable) {
                    protect = PAGE_READWRITE;
                } else if (isReadable) {
                    protect = PAGE_READONLY;
                } else {
                    protect = PAGE_NOACCESS;
                }
            }

            if (!VirtualProtect(
                    baseAddress + sec->VirtualAddress,
                    mappedSize,
                    protect,
                    &oldProtect)) {
                return false;
            }
        }
    }

#ifdef _WIN64
    const auto& exceptionDir =
        destNtHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (exceptionDir.Size > 0 && exceptionDir.VirtualAddress != 0) {
        if (exceptionDir.VirtualAddress > imageSize ||
            exceptionDir.Size > imageSize - exceptionDir.VirtualAddress) {
            return false;
        }
        const DWORD entryCount = exceptionDir.Size / sizeof(RUNTIME_FUNCTION);
        if (entryCount > 0) {
            auto* pFunctionTable = reinterpret_cast<PRUNTIME_FUNCTION>(
                baseAddress + exceptionDir.VirtualAddress);
            const BOOLEAN added = RtlAddFunctionTable(
                pFunctionTable,
                entryCount,
                reinterpret_cast<DWORD64>(baseAddress));
            std::lock_guard lock(g_loaderMutex);
            entry->exceptionTableRegistered = (added != FALSE);
        }
    }
#endif

    char dbgBuf[512];
    std::snprintf(
        dbgBuf,
        sizeof(dbgBuf),
        "[MemoryPE] Loaded module '%s' at %p (Entry=%x, Size=%x)\n",
        entry->name.c_str(),
        baseAddress,
        destNtHeaders->OptionalHeader.AddressOfEntryPoint,
        destNtHeaders->OptionalHeader.SizeOfImage);
    OutputDebugStringA(dbgBuf);

    // Invoke DllMain without holding g_loaderMutex to avoid re-entrancy deadlocks.
    bool initialized = false;
    if (destNtHeaders->OptionalHeader.AddressOfEntryPoint != 0) {
        using DllMainFn = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
        auto* pDllMain = reinterpret_cast<DllMainFn>(
            baseAddress + destNtHeaders->OptionalHeader.AddressOfEntryPoint);
        if (!pDllMain(entry->moduleHandle, DLL_PROCESS_ATTACH, nullptr)) {
            return false;
        }
        initialized = true;
    }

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
    if (data == nullptr || size < sizeof(IMAGE_DOS_HEADER)) {
        return {};
    }

    const std::string key = CanonicalModuleKey(name);
    AcquireResult existing;
    if (TryCheckExisting(key, existing)) {
        return existing;
    }

    if (ValidatePeHeaders(data, size) == nullptr) {
        return {};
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

} // namespace memory_pe_detail

HMODULE MemoryPE::LoadFromVFS(std::string_view filename) {
    return memory_pe_detail::AcquireFromVFS(filename).module;
}

HMODULE MemoryPE::LoadFromMemory(
    const char* data,
    size_t size,
    std::string_view name) {
    return memory_pe_detail::AcquireFromMemory(data, size, name).module;
}

bool MemoryPE::IsMemoryModule(HMODULE hModule) {
    std::lock_guard lock(memory_pe_detail::g_loaderMutex);
    return memory_pe_detail::g_memoryModules.find(hModule) !=
        memory_pe_detail::g_memoryModules.end();
}

FARPROC MemoryPE::GetProcAddress(HMODULE hModule, LPCSTR lpProcName) {
    if (lpProcName == nullptr) {
        return nullptr;
    }

    std::lock_guard lock(memory_pe_detail::g_loaderMutex);
    const auto it = memory_pe_detail::g_memoryModules.find(hModule);
    if (it == memory_pe_detail::g_memoryModules.end()) {
        return nullptr;
    }

    const auto& mod = *it->second;
    if (mod.baseAddress == nullptr || mod.ntHeaders == nullptr) {
        return nullptr;
    }
    BYTE* const baseAddress = mod.baseAddress;
    const DWORD imageSize = mod.ntHeaders->OptionalHeader.SizeOfImage;
    const auto& exportDir =
        mod.ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (exportDir.Size < sizeof(IMAGE_EXPORT_DIRECTORY) ||
        exportDir.VirtualAddress > imageSize ||
        exportDir.Size > imageSize - exportDir.VirtualAddress) {
        return nullptr;
    }

    const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(
        baseAddress + exportDir.VirtualAddress);
    const auto* functions = reinterpret_cast<const DWORD*>(
        baseAddress + exports->AddressOfFunctions);
    const auto* names = reinterpret_cast<const DWORD*>(
        baseAddress + exports->AddressOfNames);
    const auto* ordinals = reinterpret_cast<const WORD*>(
        baseAddress + exports->AddressOfNameOrdinals);

    const auto procedureValue = reinterpret_cast<std::uintptr_t>(lpProcName);
    if ((procedureValue >> 16) == 0) {
        const DWORD requestedOrdinal =
            static_cast<DWORD>(procedureValue & 0xFFFFU);
        if (requestedOrdinal < exports->Base) {
            return nullptr;
        }
        const DWORD functionIndex = requestedOrdinal - exports->Base;
        if (functionIndex >= exports->NumberOfFunctions) {
            return nullptr;
        }
        return reinterpret_cast<FARPROC>(baseAddress + functions[functionIndex]);
    }

    // 1. Exact match
    for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
        const char* name = reinterpret_cast<const char*>(baseAddress + names[i]);
        if (std::strcmp(name, lpProcName) == 0) {
            const DWORD functionIndex = ordinals[i];
            if (functionIndex >= exports->NumberOfFunctions) {
                return nullptr;
            }
            return reinterpret_cast<FARPROC>(baseAddress + functions[functionIndex]);
        }
    }

    // 2. Mangling compatibility fallback: 32-bit (YAPA) vs 64-bit (YAPEA)
    const char* atAt = std::strstr(lpProcName, "@@");
    if (lpProcName[0] == '?' && atAt != nullptr) {
        const std::size_t baseLen = static_cast<std::size_t>(atAt - lpProcName) + 2;
        for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
            const char* name = reinterpret_cast<const char*>(baseAddress + names[i]);
            if (std::strncmp(name, lpProcName, baseLen) == 0) {
                const DWORD functionIndex = ordinals[i];
                if (functionIndex >= exports->NumberOfFunctions) {
                    return nullptr;
                }
                return reinterpret_cast<FARPROC>(baseAddress + functions[functionIndex]);
            }
        }
    }
    return nullptr;
}

std::optional<MemoryPEAddressInfo> MemoryPE::InspectAddress(
    const void* const address) {
    const auto value = reinterpret_cast<std::uintptr_t>(address);
    std::lock_guard lock(memory_pe_detail::g_loaderMutex);
    for (const auto& [module, ownedInfo] : memory_pe_detail::g_memoryModules) {
        (void)module;
        const auto* const info = ownedInfo.get();
        if (info->baseAddress == nullptr || info->ntHeaders == nullptr) {
            continue;
        }
        const auto base = reinterpret_cast<std::uintptr_t>(info->baseAddress);
        const auto imageSize = info->ntHeaders->OptionalHeader.SizeOfImage;
        if (value < base || value - base >= imageSize) {
            continue;
        }

        const auto rva = static_cast<DWORD>(value - base);
        const IMAGE_SECTION_HEADER* section =
            IMAGE_FIRST_SECTION(info->ntHeaders);
        for (WORD index = 0U;
             index < info->ntHeaders->FileHeader.NumberOfSections;
             ++index, ++section) {
            const DWORD mappedSize = (std::max)(
                section->Misc.VirtualSize, section->SizeOfRawData);
            if (rva < section->VirtualAddress ||
                rva - section->VirtualAddress >= mappedSize) {
                continue;
            }

            char sectionName[IMAGE_SIZEOF_SHORT_NAME + 1U]{};
            std::memcpy(
                sectionName,
                section->Name,
                IMAGE_SIZEOF_SHORT_NAME);
            return MemoryPEAddressInfo{
                info->name,
                sectionName,
                rva,
                section->Characteristics};
        }
        return MemoryPEAddressInfo{info->name, {}, rva, 0U};
    }
    return std::nullopt;
}

void MemoryPE::UnloadModule(HMODULE hModule) {
    if (hModule == nullptr) {
        return;
    }
    memory_pe_detail::ReleaseModulesIterative({hModule});
}

void MemoryPE::FreeAll() {
    using memory_pe_detail::ModuleEntry;
    using memory_pe_detail::ModuleState;

    std::vector<std::shared_ptr<ModuleEntry>> snapshot;
    {
        std::lock_guard lock(memory_pe_detail::g_loaderMutex);
        snapshot.reserve(memory_pe_detail::g_memoryModules.size());
        memory_pe_detail::g_modulesByKey.clear();

        // Snapshot in reverse load order so dependents detach before dependencies.
        for (auto it = memory_pe_detail::g_loadOrder.rbegin();
             it != memory_pe_detail::g_loadOrder.rend();
             ++it) {
            const auto modIt = memory_pe_detail::g_memoryModules.find(*it);
            if (modIt != memory_pe_detail::g_memoryModules.end() &&
                modIt->second->state == ModuleState::Loaded) {
                modIt->second->state = ModuleState::Unloading;
                snapshot.push_back(modIt->second);
            }
        }
        for (auto& [handle, entry] : memory_pe_detail::g_memoryModules) {
            (void)handle;
            if (entry->state == ModuleState::Loaded) {
                entry->state = ModuleState::Unloading;
                snapshot.push_back(entry);
            }
        }
    }

    // Phase 1: detach all modules while every image remains mapped.
    for (const auto& entry : snapshot) {
        if (entry->initialized &&
            entry->ntHeaders != nullptr &&
            entry->ntHeaders->OptionalHeader.AddressOfEntryPoint != 0) {
            using DllMainFn = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
            auto* pDllMain = reinterpret_cast<DllMainFn>(
                entry->baseAddress +
                entry->ntHeaders->OptionalHeader.AddressOfEntryPoint);
            pDllMain(entry->moduleHandle, DLL_PROCESS_DETACH, nullptr);
        }
    }

    struct FreedImage {
        BYTE* baseAddress = nullptr;
        PRUNTIME_FUNCTION functionTable = nullptr;
    };
    std::vector<FreedImage> toFree;
    toFree.reserve(snapshot.size());
    {
        std::lock_guard lock(memory_pe_detail::g_loaderMutex);
        for (const auto& entry : snapshot) {
            memory_pe_detail::g_memoryModules.erase(entry->moduleHandle);
            std::erase(memory_pe_detail::g_loadOrder, entry->moduleHandle);
            entry->dependencies.clear();
            toFree.push_back({
                entry->baseAddress,
                memory_pe_detail::GetRegisteredFunctionTableLocked(*entry),
            });
            entry->baseAddress = nullptr;
            entry->ntHeaders = nullptr;
            entry->state = ModuleState::Unloaded;
        }
    }

    // Phase 2: release function tables and virtual memory outside g_loaderMutex.
    for (const auto& item : toFree) {
#ifdef _WIN64
        if (item.functionTable != nullptr) {
            RtlDeleteFunctionTable(item.functionTable);
        }
#endif
        if (item.baseAddress != nullptr) {
            VirtualFree(item.baseAddress, 0, MEM_RELEASE);
        }
    }
    memory_pe_detail::g_loaderCv.notify_all();
}
