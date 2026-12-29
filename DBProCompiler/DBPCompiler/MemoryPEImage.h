#pragma once

#include "MemoryPE.h"

#include <windows.h>

#include <cstddef>
#include <optional>
#include <string_view>

namespace dbp::memory_pe {

struct MappedImage {
    BYTE* baseAddress = nullptr;
    IMAGE_NT_HEADERS* ntHeaders = nullptr;
    bool exceptionTableRegistered = false;
};

struct ImportCallbacks {
    HMODULE (*resolveModule)(std::string_view dllName, void* context) = nullptr;
    bool (*isMemoryModule)(HMODULE module) = nullptr;
    FARPROC (*getMemoryProc)(HMODULE module, LPCSTR procName) = nullptr;
    void* context = nullptr;
};

[[nodiscard]] const IMAGE_DATA_DIRECTORY* GetImageDataDirectory(
    const IMAGE_NT_HEADERS* ntHeaders,
    DWORD index) noexcept;

[[nodiscard]] const IMAGE_NT_HEADERS* ValidatePeHeaders(
    const char* data,
    std::size_t size);

[[nodiscard]] bool MapImageSectionsAndRelocations(
    const char* data,
    std::size_t size,
    MappedImage& outImage);

[[nodiscard]] bool ResolveImageImports(
    const MappedImage& image,
    const ImportCallbacks& callbacks);

[[nodiscard]] bool ApplyImageSectionProtections(const MappedImage& image);

[[nodiscard]] bool TryRegisterImageExceptionTable(const MappedImage& image);

[[nodiscard]] PRUNTIME_FUNCTION TakeRegisteredFunctionTable(
    MappedImage& image) noexcept;

void ReleaseImageResources(
    BYTE* baseAddress,
    PRUNTIME_FUNCTION functionTable) noexcept;

[[nodiscard]] FARPROC ResolveImageExport(
    const MappedImage& image,
    LPCSTR lpProcName);

[[nodiscard]] std::optional<MemoryPEAddressInfo> InspectImageAddress(
    const MappedImage& image,
    std::string_view moduleName,
    const void* address);

} // namespace dbp::memory_pe
