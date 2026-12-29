#include "MemoryPEImage.h"
#include "VFSHooks.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace dbp::memory_pe {

const IMAGE_DATA_DIRECTORY* GetImageDataDirectory(
    const IMAGE_NT_HEADERS* ntHeaders,
    const DWORD index) noexcept {
    if (ntHeaders == nullptr ||
        index >= IMAGE_NUMBEROF_DIRECTORY_ENTRIES ||
        index >= ntHeaders->OptionalHeader.NumberOfRvaAndSizes) {
        return nullptr;
    }
    return &ntHeaders->OptionalHeader.DataDirectory[index];
}

const IMAGE_NT_HEADERS* ValidatePeHeaders(
    const char* data,
    std::size_t size) {
    if (data == nullptr ||
        size < sizeof(IMAGE_DOS_HEADER) + sizeof(IMAGE_NT_HEADERS)) {
        return nullptr;
    }

    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);
    if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE) {
        return nullptr;
    }
    if (dosHeader->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) ||
        static_cast<std::size_t>(dosHeader->e_lfanew) >
            size - sizeof(IMAGE_NT_HEADERS)) {
        return nullptr;
    }

    const std::size_t ntOffset = static_cast<std::size_t>(dosHeader->e_lfanew);
    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        data + ntOffset);
    if (ntHeaders->Signature != IMAGE_NT_SIGNATURE) {
        return nullptr;
    }

    // Native x64 loader: only 64-bit PE images are mappable.
    if (ntHeaders->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        ntHeaders->FileHeader.SizeOfOptionalHeader !=
            sizeof(IMAGE_OPTIONAL_HEADER64) ||
        ntHeaders->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return nullptr;
    }

    const DWORD imageSize = ntHeaders->OptionalHeader.SizeOfImage;
    const DWORD headerSize = ntHeaders->OptionalHeader.SizeOfHeaders;
    if (imageSize == 0 || headerSize > imageSize || headerSize > size) {
        return nullptr;
    }
    if (ntHeaders->FileHeader.NumberOfSections > 96) {
        return nullptr;
    }

    const std::size_t sectionTableOffset =
        ntOffset + sizeof(IMAGE_NT_HEADERS);
    const std::size_t sectionTableSize =
        static_cast<std::size_t>(ntHeaders->FileHeader.NumberOfSections) *
        sizeof(IMAGE_SECTION_HEADER);
    if (sectionTableOffset > headerSize ||
        sectionTableSize > headerSize - sectionTableOffset) {
        return nullptr;
    }
    return ntHeaders;
}

bool MapImageSectionsAndRelocations(
    const char* data,
    std::size_t size,
    MappedImage& outImage) {
    outImage = {};
    if (ValidatePeHeaders(data, size) == nullptr) {
        return false;
    }

    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);
    const std::size_t ntOffset = static_cast<std::size_t>(dosHeader->e_lfanew);
    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        data + ntOffset);

    BYTE* baseAddress = static_cast<BYTE*>(VirtualAlloc(
        nullptr,
        ntHeaders->OptionalHeader.SizeOfImage,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE));
    if (baseAddress == nullptr) {
        return false;
    }

    std::memcpy(baseAddress, data, ntHeaders->OptionalHeader.SizeOfHeaders);
    auto* destNtHeaders = reinterpret_cast<IMAGE_NT_HEADERS*>(
        baseAddress + ntOffset);
    const DWORD imageSize = destNtHeaders->OptionalHeader.SizeOfImage;
    const DWORD headerSize = destNtHeaders->OptionalHeader.SizeOfHeaders;

    // Copy sections (rejecting any section that overlaps mapped headers/NT headers).
    IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(destNtHeaders);
    for (WORD i = 0; i < destNtHeaders->FileHeader.NumberOfSections; ++i, ++section) {
        if (section->SizeOfRawData == 0) {
            continue;
        }
        if (section->VirtualAddress < headerSize ||
            section->PointerToRawData > size ||
            section->SizeOfRawData > size - section->PointerToRawData ||
            section->VirtualAddress > imageSize ||
            section->SizeOfRawData > imageSize - section->VirtualAddress) {
            VirtualFree(baseAddress, 0, MEM_RELEASE);
            return false;
        }
        std::memcpy(
            baseAddress + section->VirtualAddress,
            data + section->PointerToRawData,
            section->SizeOfRawData);
    }

    // Apply base relocations
    const auto* relocDir =
        GetImageDataDirectory(destNtHeaders, IMAGE_DIRECTORY_ENTRY_BASERELOC);
    if (relocDir != nullptr && relocDir->Size > 0) {
        if (relocDir->VirtualAddress > imageSize ||
            relocDir->Size > imageSize - relocDir->VirtualAddress) {
            VirtualFree(baseAddress, 0, MEM_RELEASE);
            return false;
        }
        const auto delta = static_cast<std::uintptr_t>(
            reinterpret_cast<std::uintptr_t>(baseAddress) -
            static_cast<std::uintptr_t>(destNtHeaders->OptionalHeader.ImageBase));
        if (delta != 0) {
            auto* reloc = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
                baseAddress + relocDir->VirtualAddress);
            std::size_t parsedBytes = 0;
            while (parsedBytes + sizeof(IMAGE_BASE_RELOCATION) <= relocDir->Size &&
                   reloc->VirtualAddress != 0) {
                const DWORD sizeOfBlock = reloc->SizeOfBlock;
                if (sizeOfBlock < sizeof(IMAGE_BASE_RELOCATION) ||
                    sizeOfBlock > relocDir->Size - parsedBytes) {
                    VirtualFree(baseAddress, 0, MEM_RELEASE);
                    return false;
                }
                const auto* relInfo = reinterpret_cast<const WORD*>(
                    reinterpret_cast<const BYTE*>(reloc) +
                    sizeof(IMAGE_BASE_RELOCATION));
                const DWORD count =
                    (sizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
                for (DWORD i = 0; i < count; ++i) {
                    const WORD type = static_cast<WORD>(relInfo[i] >> 12);
                    const std::size_t offset =
                        static_cast<std::size_t>(relInfo[i] & 0x0FFFU);
                    const std::size_t blockRva =
                        static_cast<std::size_t>(reloc->VirtualAddress);
                    if (type == IMAGE_REL_BASED_HIGHLOW) {
                        if (blockRva > imageSize ||
                            offset > imageSize - blockRva ||
                            imageSize - blockRva - offset < sizeof(DWORD)) {
                            VirtualFree(baseAddress, 0, MEM_RELEASE);
                            return false;
                        }
                        auto* patchAddr = reinterpret_cast<DWORD*>(
                            baseAddress + blockRva + offset);
                        *patchAddr += static_cast<DWORD>(delta);
                    } else if (type == IMAGE_REL_BASED_DIR64) {
                        if (blockRva > imageSize ||
                            offset > imageSize - blockRva ||
                            imageSize - blockRva - offset < sizeof(std::uintptr_t)) {
                            VirtualFree(baseAddress, 0, MEM_RELEASE);
                            return false;
                        }
                        auto* patchAddr = reinterpret_cast<std::uintptr_t*>(
                            baseAddress + blockRva + offset);
                        *patchAddr += delta;
                    }
                }
                parsedBytes += sizeOfBlock;
                reloc = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
                    reinterpret_cast<BYTE*>(reloc) + sizeOfBlock);
            }
        }
    }

    outImage.baseAddress = baseAddress;
    outImage.ntHeaders = destNtHeaders;
    outImage.exceptionTableRegistered = false;
    return true;
}

bool ResolveImageImports(
    const MappedImage& image,
    const ImportCallbacks& callbacks) {
    if (image.baseAddress == nullptr ||
        image.ntHeaders == nullptr ||
        callbacks.resolveModule == nullptr ||
        callbacks.isMemoryModule == nullptr ||
        callbacks.getMemoryProc == nullptr) {
        return false;
    }

    BYTE* const baseAddress = image.baseAddress;
    const DWORD imageSize = image.ntHeaders->OptionalHeader.SizeOfImage;
    const auto* importDir =
        GetImageDataDirectory(image.ntHeaders, IMAGE_DIRECTORY_ENTRY_IMPORT);
    if (importDir == nullptr || importDir->Size == 0) {
        return true;
    }
    if (importDir->VirtualAddress > imageSize ||
        importDir->Size > imageSize - importDir->VirtualAddress) {
        return false;
    }

    auto* importDesc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        baseAddress + importDir->VirtualAddress);
    std::size_t parsedDescBytes = 0;
    while (parsedDescBytes + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= importDir->Size &&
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

        const HMODULE hImport = callbacks.resolveModule(
            std::string_view(dllName, dllNameLen),
            callbacks.context);
        if (hImport == nullptr) {
            return false;
        }

        const std::size_t firstThunkRva =
            static_cast<std::size_t>(importDesc->FirstThunk);
        const std::size_t origRva = importDesc->OriginalFirstThunk != 0
            ? static_cast<std::size_t>(importDesc->OriginalFirstThunk)
            : firstThunkRva;
        if (firstThunkRva > imageSize ||
            imageSize - firstThunkRva < sizeof(IMAGE_THUNK_DATA) ||
            origRva > imageSize ||
            imageSize - origRva < sizeof(IMAGE_THUNK_DATA)) {
            return false;
        }

        const bool importIsMemoryModule = callbacks.isMemoryModule(hImport);
        std::size_t thunkOffset = 0;
        for (;;) {
            if (thunkOffset > imageSize - firstThunkRva ||
                imageSize - firstThunkRva - thunkOffset < sizeof(IMAGE_THUNK_DATA) ||
                thunkOffset > imageSize - origRva ||
                imageSize - origRva - thunkOffset < sizeof(IMAGE_THUNK_DATA)) {
                return false;
            }
            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
                baseAddress + firstThunkRva + thunkOffset);
            const auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA*>(
                baseAddress + origRva + thunkOffset);
            if (origThunk->u1.AddressOfData == 0) {
                break;
            }

            FARPROC proc = nullptr;
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) {
                const auto ordinal = reinterpret_cast<LPCSTR>(
                    IMAGE_ORDINAL(origThunk->u1.Ordinal));
                proc = importIsMemoryModule
                    ? callbacks.getMemoryProc(hImport, ordinal)
                    : ::GetProcAddress(hImport, ordinal);
            } else {
                const std::uintptr_t nameDataRva =
                    static_cast<std::uintptr_t>(origThunk->u1.AddressOfData);
                if (nameDataRva > imageSize ||
                    imageSize - nameDataRva <= sizeof(WORD)) {
                    return false;
                }
                const auto* importName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                    baseAddress + nameDataRva);
                const char* funcName = reinterpret_cast<const char*>(importName->Name);
                const std::size_t maxFuncNameLen =
                    imageSize - nameDataRva - sizeof(WORD);
                std::size_t funcNameLen = 0;
                while (funcNameLen < maxFuncNameLen &&
                       funcName[funcNameLen] != '\0') {
                    ++funcNameLen;
                }
                if (funcNameLen == maxFuncNameLen) {
                    return false;
                }

                // IAT redirection / hook interception for memory loaded modules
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
                        ? callbacks.getMemoryProc(hImport, funcName)
                        : ::GetProcAddress(hImport, funcName);
                }
            }

            if (proc == nullptr) {
                return false;
            }

            thunk->u1.Function = reinterpret_cast<DWORD_PTR>(proc);
            thunkOffset += sizeof(IMAGE_THUNK_DATA);
        }
        ++importDesc;
        parsedDescBytes += sizeof(IMAGE_IMPORT_DESCRIPTOR);
    }
    return true;
}

bool ApplyImageSectionProtections(const MappedImage& image) {
    if (image.baseAddress == nullptr || image.ntHeaders == nullptr) {
        return false;
    }

    BYTE* const baseAddress = image.baseAddress;
    const DWORD imageSize = image.ntHeaders->OptionalHeader.SizeOfImage;
    DWORD oldProtect = 0;
    if (!VirtualProtect(
            baseAddress,
            image.ntHeaders->OptionalHeader.SizeOfHeaders,
            PAGE_READONLY,
            &oldProtect)) {
        return false;
    }

    IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(image.ntHeaders);
    for (WORD i = 0; i < image.ntHeaders->FileHeader.NumberOfSections; ++i, ++sec) {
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
    return true;
}

bool TryRegisterImageExceptionTable(const MappedImage& image) {
#ifdef _WIN64
    if (image.baseAddress == nullptr || image.ntHeaders == nullptr) {
        return false;
    }
    const DWORD imageSize = image.ntHeaders->OptionalHeader.SizeOfImage;
    const auto* exceptionDir =
        GetImageDataDirectory(image.ntHeaders, IMAGE_DIRECTORY_ENTRY_EXCEPTION);
    if (exceptionDir == nullptr ||
        exceptionDir->Size == 0 ||
        exceptionDir->VirtualAddress == 0) {
        return false;
    }
    if (exceptionDir->VirtualAddress > imageSize ||
        exceptionDir->Size > imageSize - exceptionDir->VirtualAddress) {
        return false;
    }
    const DWORD entryCount = exceptionDir->Size / sizeof(RUNTIME_FUNCTION);
    if (entryCount == 0) {
        return false;
    }
    auto* pFunctionTable = reinterpret_cast<PRUNTIME_FUNCTION>(
        image.baseAddress + exceptionDir->VirtualAddress);
    return RtlAddFunctionTable(
               pFunctionTable,
               entryCount,
               reinterpret_cast<DWORD64>(image.baseAddress)) != FALSE;
#else
    (void)image;
    return false;
#endif
}

PRUNTIME_FUNCTION TakeRegisteredFunctionTable(MappedImage& image) noexcept {
#ifdef _WIN64
    if (!image.exceptionTableRegistered || image.ntHeaders == nullptr) {
        return nullptr;
    }
    const auto* exceptionDir =
        GetImageDataDirectory(image.ntHeaders, IMAGE_DIRECTORY_ENTRY_EXCEPTION);
    image.exceptionTableRegistered = false;
    if (exceptionDir == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<PRUNTIME_FUNCTION>(
        image.baseAddress + exceptionDir->VirtualAddress);
#else
    (void)image;
    return nullptr;
#endif
}

void ReleaseImageResources(
    BYTE* baseAddress,
    PRUNTIME_FUNCTION functionTable) noexcept {
#ifdef _WIN64
    if (functionTable != nullptr) {
        RtlDeleteFunctionTable(functionTable);
    }
#else
    (void)functionTable;
#endif
    if (baseAddress != nullptr) {
        VirtualFree(baseAddress, 0, MEM_RELEASE);
    }
}

FARPROC ResolveImageExport(
    const MappedImage& image,
    LPCSTR lpProcName) {
    if (lpProcName == nullptr ||
        image.baseAddress == nullptr ||
        image.ntHeaders == nullptr) {
        return nullptr;
    }

    BYTE* const baseAddress = image.baseAddress;
    const std::size_t imageSize =
        static_cast<std::size_t>(image.ntHeaders->OptionalHeader.SizeOfImage);
    const auto* exportDir =
        GetImageDataDirectory(image.ntHeaders, IMAGE_DIRECTORY_ENTRY_EXPORT);
    if (exportDir == nullptr ||
        exportDir->Size < sizeof(IMAGE_EXPORT_DIRECTORY) ||
        exportDir->VirtualAddress > imageSize ||
        exportDir->Size > imageSize - exportDir->VirtualAddress) {
        return nullptr;
    }

    const std::size_t exportStart =
        static_cast<std::size_t>(exportDir->VirtualAddress);
    const std::size_t exportEnd =
        exportStart + static_cast<std::size_t>(exportDir->Size);
    const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(
        baseAddress + exportStart);

    const std::size_t funcCount =
        static_cast<std::size_t>(exports->NumberOfFunctions);
    const std::size_t nameCount =
        static_cast<std::size_t>(exports->NumberOfNames);
    const std::size_t funcsRva =
        static_cast<std::size_t>(exports->AddressOfFunctions);
    if (funcCount == 0 ||
        funcsRva > imageSize ||
        funcCount > (imageSize - funcsRva) / sizeof(DWORD)) {
        return nullptr;
    }
    const auto* functions = reinterpret_cast<const DWORD*>(
        baseAddress + funcsRva);

    auto resolveByFunctionIndex = [&](const DWORD functionIndex) -> FARPROC {
        if (functionIndex >= exports->NumberOfFunctions) {
            return nullptr;
        }
        const std::size_t funcRva =
            static_cast<std::size_t>(functions[functionIndex]);
        // Reject zero RVAs, out-of-image RVAs, and forwarded exports (pointing into export dir).
        if (funcRva == 0 ||
            funcRva >= imageSize ||
            (funcRva >= exportStart && funcRva < exportEnd)) {
            return nullptr;
        }
        return reinterpret_cast<FARPROC>(baseAddress + funcRva);
    };

    const auto procedureValue = reinterpret_cast<std::uintptr_t>(lpProcName);
    if ((procedureValue >> 16) == 0) {
        const DWORD requestedOrdinal =
            static_cast<DWORD>(procedureValue & 0xFFFFU);
        if (requestedOrdinal < exports->Base) {
            return nullptr;
        }
        return resolveByFunctionIndex(requestedOrdinal - exports->Base);
    }

    if (nameCount == 0) {
        return nullptr;
    }
    const std::size_t namesRva =
        static_cast<std::size_t>(exports->AddressOfNames);
    const std::size_t ordinalsRva =
        static_cast<std::size_t>(exports->AddressOfNameOrdinals);
    if (namesRva > imageSize ||
        nameCount > (imageSize - namesRva) / sizeof(DWORD) ||
        ordinalsRva > imageSize ||
        nameCount > (imageSize - ordinalsRva) / sizeof(WORD)) {
        return nullptr;
    }

    const auto* names = reinterpret_cast<const DWORD*>(baseAddress + namesRva);
    const auto* ordinals = reinterpret_cast<const WORD*>(baseAddress + ordinalsRva);

    auto readBoundedName = [&](const DWORD rva, std::string_view& outName) -> bool {
        if (rva >= imageSize) {
            return false;
        }
        const char* str = reinterpret_cast<const char*>(baseAddress + rva);
        const std::size_t maxLen = imageSize - static_cast<std::size_t>(rva);
        const void* nul = std::memchr(str, '\0', maxLen);
        if (nul == nullptr) {
            return false;
        }
        const std::size_t len =
            static_cast<std::size_t>(static_cast<const char*>(nul) - str);
        outName = std::string_view(str, len);
        return true;
    };

    const std::string_view targetName(lpProcName);

    // 1. Exact match
    for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
        std::string_view name;
        if (!readBoundedName(names[i], name)) {
            continue;
        }
        if (name == targetName) {
            return resolveByFunctionIndex(ordinals[i]);
        }
    }

    // 2. Mangling compatibility fallback: 32-bit (YAPA) vs 64-bit (YAPEA)
    const std::size_t atAt = targetName.find("@@");
    if (!targetName.empty() &&
        targetName.front() == '?' &&
        atAt != std::string_view::npos) {
        const std::string_view prefix = targetName.substr(0, atAt + 2);
        for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
            std::string_view name;
            if (!readBoundedName(names[i], name)) {
                continue;
            }
            if (name.starts_with(prefix)) {
                return resolveByFunctionIndex(ordinals[i]);
            }
        }
    }
    return nullptr;
}

std::optional<MemoryPEAddressInfo> InspectImageAddress(
    const MappedImage& image,
    std::string_view moduleName,
    const void* const address) {
    if (image.baseAddress == nullptr || image.ntHeaders == nullptr) {
        return std::nullopt;
    }

    const auto value = reinterpret_cast<std::uintptr_t>(address);
    const auto base = reinterpret_cast<std::uintptr_t>(image.baseAddress);
    const auto imageSize = image.ntHeaders->OptionalHeader.SizeOfImage;
    if (value < base || value - base >= imageSize) {
        return std::nullopt;
    }

    const auto rva = static_cast<DWORD>(value - base);
    const IMAGE_SECTION_HEADER* section =
        IMAGE_FIRST_SECTION(image.ntHeaders);
    for (WORD index = 0U;
         index < image.ntHeaders->FileHeader.NumberOfSections;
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
            std::string(moduleName),
            sectionName,
            rva,
            section->Characteristics};
    }
    return MemoryPEAddressInfo{std::string(moduleName), {}, rva, 0U};
}

} // namespace dbp::memory_pe
