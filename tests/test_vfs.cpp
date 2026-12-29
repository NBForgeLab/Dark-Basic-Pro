#include <gtest/gtest.h>
#include "VFSHooks.h"
#include "MemoryPE.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::string ReadHandle(HANDLE handle, const DWORD count) {
    std::string result(count, '\0');
    DWORD bytesRead = 0;
    EXPECT_TRUE(Hook_ReadFile(
        handle,
        result.data(),
        count,
        &bytesRead,
        nullptr));
    result.resize(bytesRead);
    return result;
}

} // namespace

TEST(VFSRegistryTest, OwnsRegisteredBytesAfterCallerIsDestroyed) {
    VFSRegistry::Clear();
    {
        std::vector<std::uint8_t> temporary{
            'V', 'F', 'S', ' ', 'o', 'w', 'n', 'e', 'd',
        };
        ASSERT_TRUE(VFSRegistry::RegisterOwned(
            "test.txt",
            std::move(temporary)));
    }

    EXPECT_TRUE(VFSRegistry::Exists("test.txt"));
    EXPECT_FALSE(VFSRegistry::Exists("nonexistent.txt"));

    const auto opened = VFSRegistry::Open("test.txt");
    ASSERT_TRUE(opened) << opened.error().message;
    std::array<char, 32> bytes{};
    const auto read = opened.value()->Read(bytes.data(), bytes.size());
    ASSERT_TRUE(read) << read.error().message;
    EXPECT_EQ(std::string(bytes.data(), read.value()), "VFS owned");
    
    VFSRegistry::Clear();
    EXPECT_FALSE(VFSRegistry::Exists("test.txt"));
}

TEST(VFSHooksTest, InterceptFileOperations) {
    VFSRegistry::Clear();
    std::string testData = "In-memory file data";
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "virtual_file.txt",
        std::vector<std::uint8_t>(
            testData.begin(),
            testData.end())));

    // Initialize hooks
    ASSERT_TRUE(VFSHooks::Initialize());
    EXPECT_TRUE(VFSHooks::IsHookActive());

    // Attempt to open virtual file using VFS Hook directly
    HANDLE hFile = Hook_CreateFileA("virtual_file.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    ASSERT_NE(hFile, INVALID_HANDLE_VALUE);

    // Verify size
    DWORD size = Hook_GetFileSize(hFile, NULL);
    EXPECT_EQ(size, testData.size());

    // Verify reading
    char buffer[100] = {0};
    DWORD bytesRead = 0;
    BOOL readRes = Hook_ReadFile(hFile, buffer, static_cast<DWORD>(testData.size()), &bytesRead, NULL);
    EXPECT_TRUE(readRes);
    EXPECT_EQ(bytesRead, testData.size());
    EXPECT_STREQ(buffer, testData.c_str());

    // Close handle
    Hook_CloseHandle(hFile);

    // Shutdown hooks
    VFSHooks::Shutdown();
    VFSRegistry::Clear();
}

TEST(VFSHooksTest, UsesExactPathsWithoutImplicitBasenameAliases) {
    VFSRegistry::Clear();
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "media/same.dat",
        std::vector<std::uint8_t>{'v', 'f', 's'}));

    const auto root =
        std::filesystem::temp_directory_path() / "dbp-vfs-exact-path";
    std::filesystem::create_directories(root);
    const auto diskPath = root / "same.dat";
    {
        std::ofstream output(diskPath, std::ios::binary | std::ios::trunc);
        output << "disk";
    }

    const auto diskHandle = Hook_CreateFileW(
        diskPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    ASSERT_NE(diskHandle, INVALID_HANDLE_VALUE);
    EXPECT_EQ(ReadHandle(diskHandle, 4), "disk");
    EXPECT_TRUE(Hook_CloseHandle(diskHandle));

    const auto virtualHandle = Hook_CreateFileA(
        "media\\same.dat",
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    ASSERT_NE(virtualHandle, INVALID_HANDLE_VALUE);
    EXPECT_EQ(ReadHandle(virtualHandle, 3), "vfs");
    EXPECT_TRUE(Hook_CloseHandle(virtualHandle));

    VFSRegistry::Clear();
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

TEST(VFSHooksTest, MaintainsIndependentCursorsAndLifetimeAcrossClear) {
    VFSRegistry::Clear();
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "cursor.bin",
        std::vector<std::uint8_t>{'a', 'b', 'c', 'd'}));
    const auto first = Hook_CreateFileA(
        "cursor.bin", GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const auto second = Hook_CreateFileA(
        "cursor.bin", GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(first, INVALID_HANDLE_VALUE);
    ASSERT_NE(second, INVALID_HANDLE_VALUE);

    EXPECT_EQ(ReadHandle(first, 2), "ab");
    EXPECT_EQ(ReadHandle(second, 3), "abc");
    EXPECT_EQ(
        Hook_SetFilePointer(first, 0, nullptr, FILE_BEGIN),
        0U);
    VFSRegistry::Clear();
    EXPECT_EQ(ReadHandle(first, 4), "abcd");
    EXPECT_EQ(ReadHandle(second, 1), "d");
    EXPECT_TRUE(Hook_CloseHandle(first));
    EXPECT_TRUE(Hook_CloseHandle(second));
}

TEST(VFSHooksTest, NeverFallsBackToDiskForMountedWriteRequests) {
    VFSRegistry::Clear();
    const auto diskPath =
        std::filesystem::path("vfs-mounted-write-test.dat");
    {
        std::ofstream output(
            diskPath,
            std::ios::binary | std::ios::trunc);
        output << "disk";
    }
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        diskPath.string(),
        std::vector<std::uint8_t>{'v', 'f', 's'}));

    const auto handle = Hook_CreateFileA(
        diskPath.string().c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    EXPECT_EQ(handle, INVALID_HANDLE_VALUE);
    EXPECT_EQ(GetLastError(), ERROR_ACCESS_DENIED);
    std::ifstream input(diskPath, std::ios::binary);
    std::string contents{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>(),
    };
    input.close();
    EXPECT_EQ(contents, "disk");
    VFSRegistry::Clear();
    std::error_code ignored;
    std::filesystem::remove(diskPath, ignored);
}

TEST(VFSHooksTest, SupportsConcurrentOpenReadAndClose) {
    VFSRegistry::Clear();
    const std::string expected(4096, 'q');
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "concurrent.bin",
        std::vector<std::uint8_t>(expected.begin(), expected.end())));

    std::vector<std::future<bool>> operations;
    for (std::size_t index = 0; index < 16; ++index) {
        operations.push_back(std::async(std::launch::async, [&expected] {
            const auto handle = Hook_CreateFileA(
                "concurrent.bin", GENERIC_READ, FILE_SHARE_READ, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE) {
                return false;
            }
            const auto contents =
                ReadHandle(handle, static_cast<DWORD>(expected.size()));
            return Hook_CloseHandle(handle) &&
                contents == expected;
        }));
    }
    for (auto& operation : operations) {
        EXPECT_TRUE(operation.get());
    }
    VFSRegistry::Clear();
}

TEST(VFSHooksTest, FallbackToRealFile) {
    // Write a real temp file
    std::string realFilename = "real_temp_file.txt";
    std::ofstream out(realFilename);
    out << "Real file data on disk";
    out.close();

    // Initialize hooks
    ASSERT_TRUE(VFSHooks::Initialize());

    // Attempt to open the real file (not registered in VFS) via VFS Hook
    HANDLE hFile = Hook_CreateFileA(realFilename.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    ASSERT_NE(hFile, INVALID_HANDLE_VALUE);

    char buffer[100] = {0};
    DWORD bytesRead = 0;
    BOOL readRes = Hook_ReadFile(hFile, buffer, 22, &bytesRead, NULL);
    EXPECT_TRUE(readRes);
    EXPECT_EQ(bytesRead, 22);
    EXPECT_STREQ(buffer, "Real file data on disk");

    Hook_CloseHandle(hFile);
    VFSHooks::Shutdown();
    std::remove(realFilename.c_str());
}

TEST(MemoryPETest, LoadModuleAndResolveExports) {
    std::string dllPath =
        (std::filesystem::path(DBP_TEST_SOURCE_ROOT) /
         "Install/Compiler/plugins/DBProTransformsDebug.dll").string();
    std::ifstream in(dllPath, std::ios::binary);
    ASSERT_TRUE(in.is_open()) << "Failed to find DBProTransformsDebug.dll for testing";

    std::vector<char> buffer((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();

    VFSRegistry::Clear();
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "DBProTransformsDebug.dll",
        std::vector<std::uint8_t>(buffer.begin(), buffer.end())));

    ASSERT_TRUE(VFSHooks::Initialize());

    HMODULE hModule = MemoryPE::LoadFromVFS("DBProTransformsDebug.dll");
    ASSERT_NE(hModule, nullptr);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hModule));

    // Must resolve exports via memory module resolver Hook_GetProcAddress or MemoryPE::GetProcAddress
    FARPROC pFunc = Hook_GetProcAddress(hModule, "Constructor");
    if (!pFunc) {
        pFunc = Hook_GetProcAddress(hModule, "MD5");
    }
    if (!pFunc) {
        pFunc = Hook_GetProcAddress(hModule, "UpdateTransformsPtr");
    }
    EXPECT_NE(pFunc, nullptr);

    MemoryPE::UnloadModule(hModule);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hModule));

    VFSHooks::Shutdown();
    VFSRegistry::Clear();
}

namespace {

using SyntheticDllMainFn = BOOL(WINAPI*)(HINSTANCE, DWORD, std::uint64_t);

struct SyntheticEvent {
    std::uint64_t tag = 0;
    DWORD reason = 0;
    HMODULE module = nullptr;
};

struct SyntheticState {
    std::mutex mutex;
    std::vector<SyntheticEvent> events;
    std::function<BOOL(HINSTANCE, DWORD, std::uint64_t)> onDllMain;

    void Reset() {
        std::lock_guard lock(mutex);
        events.clear();
        onDllMain = nullptr;
    }

    std::size_t Count(const std::uint64_t tag, const DWORD reason) {
        std::lock_guard lock(mutex);
        return static_cast<std::size_t>(std::count_if(
            events.begin(),
            events.end(),
            [tag, reason](const SyntheticEvent& event) {
                return event.tag == tag && event.reason == reason;
            }));
    }

    std::optional<std::size_t> FirstIndex(
        const std::uint64_t tag,
        const DWORD reason) {
        std::lock_guard lock(mutex);
        for (std::size_t i = 0; i < events.size(); ++i) {
            if (events[i].tag == tag && events[i].reason == reason) {
                return i;
            }
        }
        return std::nullopt;
    }
};

SyntheticState g_syntheticState;

BOOL WINAPI SyntheticDllMainTrampoline(
    const HINSTANCE module,
    const DWORD reason,
    const std::uint64_t tag) {
    std::function<BOOL(HINSTANCE, DWORD, std::uint64_t)> callback;
    {
        std::lock_guard lock(g_syntheticState.mutex);
        g_syntheticState.events.push_back({tag, reason, module});
        callback = g_syntheticState.onDllMain;
    }
    if (callback) {
        return callback(module, reason, tag);
    }
    return TRUE;
}

struct SyntheticImportSpec {
    std::string dllName;
    std::vector<std::string> functions;
};

std::vector<std::uint8_t> BuildSyntheticPe64Dll(
    const std::uint64_t tag,
    const std::uint32_t pingValue,
    const std::vector<SyntheticImportSpec>& imports = {}) {
    constexpr DWORD kFileAlign = 0x200;
    constexpr DWORD kTextRva = 0x1000;
    constexpr DWORD kRdataRva = 0x2000;
    constexpr DWORD kDataRva = 0x3000;
    constexpr DWORD kSectionSize = 0x1000;
    constexpr DWORD kImageSize = 0x4000;
    constexpr DWORD kTextRaw = 0x200;
    constexpr DWORD kRdataRaw = 0x1200;
    constexpr DWORD kDataRaw = 0x2200;
    constexpr DWORD kFileSize = 0x3200;

    std::vector<std::uint8_t> image(kFileSize, 0);
    auto writeAt = [&image](const std::size_t offset, const auto& value) {
        if (offset + sizeof(value) > image.size()) {
            throw std::out_of_range("Synthetic PE writeAt out of bounds");
        }
        std::memcpy(image.data() + offset, &value, sizeof(value));
    };
    auto writeBytes = [&image](
                          const std::size_t offset,
                          const void* src,
                          const std::size_t count) {
        if (offset + count > image.size()) {
            throw std::out_of_range("Synthetic PE writeBytes out of bounds");
        }
        std::memcpy(image.data() + offset, src, count);
    };

    // DOS header
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x40;
    writeAt(0, dos);

    // NT64 headers
    IMAGE_NT_HEADERS64 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt.FileHeader.NumberOfSections = 3;
    nt.FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt.FileHeader.Characteristics =
        IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_DLL;
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.AddressOfEntryPoint = kTextRva;
    nt.OptionalHeader.BaseOfCode = kTextRva;
    nt.OptionalHeader.ImageBase = 0x180000000ULL;
    nt.OptionalHeader.SectionAlignment = 0x1000;
    nt.OptionalHeader.FileAlignment = kFileAlign;
    nt.OptionalHeader.SizeOfImage = kImageSize;
    nt.OptionalHeader.SizeOfHeaders = kFileAlign;
    nt.OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_GUI;
    nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;

    // Export directory placed at start of .rdata
    const DWORD exportRva = kRdataRva;
    constexpr DWORD kExportNameOffset = 0x60;
    constexpr DWORD kExportFuncsOffset = 0x40;
    constexpr DWORD kExportNamesOffset = 0x44;
    constexpr DWORD kExportOrdinalsOffset = 0x48;
    constexpr DWORD kDllNameOffset = 0x50;
    constexpr DWORD kPingRva = kTextRva + 0x40;

    IMAGE_EXPORT_DIRECTORY exp{};
    exp.Name = kRdataRva + kDllNameOffset;
    exp.Base = 1;
    exp.NumberOfFunctions = 1;
    exp.NumberOfNames = 1;
    exp.AddressOfFunctions = kRdataRva + kExportFuncsOffset;
    exp.AddressOfNames = kRdataRva + kExportNamesOffset;
    exp.AddressOfNameOrdinals = kRdataRva + kExportOrdinalsOffset;
    writeAt(kRdataRaw, exp);
    writeAt(kRdataRaw + kExportFuncsOffset, kPingRva);
    const DWORD pingNameRva = kRdataRva + kExportNameOffset;
    writeAt(kRdataRaw + kExportNamesOffset, pingNameRva);
    const WORD pingOrdinal = 0;
    writeAt(kRdataRaw + kExportOrdinalsOffset, pingOrdinal);
    const char modName[] = "synth.dll";
    writeBytes(kRdataRaw + kDllNameOffset, modName, sizeof(modName));
    const char pingName[] = "Ping";
    writeBytes(kRdataRaw + kExportNameOffset, pingName, sizeof(pingName));

    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress =
        exportRva;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size =
        sizeof(IMAGE_EXPORT_DIRECTORY);

    // Import descriptors in .rdata, IAT thunks in .data
    if (!imports.empty()) {
        const DWORD descTableOffset = 0x100;
        const DWORD descTableSize =
            static_cast<DWORD>((imports.size() + 1) * sizeof(IMAGE_IMPORT_DESCRIPTOR));
        DWORD rdataCursor = descTableOffset + descTableSize;
        DWORD iatCursor = 0;

        for (std::size_t i = 0; i < imports.size(); ++i) {
            const auto& spec = imports[i];
            const DWORD dllNameOff = rdataCursor;
            writeBytes(
                kRdataRaw + dllNameOff,
                spec.dllName.c_str(),
                spec.dllName.size() + 1);
            rdataCursor += static_cast<DWORD>((spec.dllName.size() + 2) & ~1U);

            const DWORD oftOff = rdataCursor;
            const DWORD thunkCount = static_cast<DWORD>(spec.functions.size() + 1);
            rdataCursor += thunkCount * static_cast<DWORD>(sizeof(IMAGE_THUNK_DATA64));

            const DWORD iatOff = iatCursor;
            iatCursor += thunkCount * static_cast<DWORD>(sizeof(IMAGE_THUNK_DATA64));

            for (std::size_t f = 0; f < spec.functions.size(); ++f) {
                const DWORD ibnOff = rdataCursor;
                const WORD hint = 0;
                writeAt(kRdataRaw + ibnOff, hint);
                writeBytes(
                    kRdataRaw + ibnOff + sizeof(WORD),
                    spec.functions[f].c_str(),
                    spec.functions[f].size() + 1);
                rdataCursor += static_cast<DWORD>(
                    ((sizeof(WORD) + spec.functions[f].size() + 1) + 1) & ~1U);

                IMAGE_THUNK_DATA64 thunk{};
                thunk.u1.AddressOfData = kRdataRva + ibnOff;
                writeAt(kRdataRaw + oftOff + f * sizeof(thunk), thunk);
                writeAt(kDataRaw + iatOff + f * sizeof(thunk), thunk);
            }

            IMAGE_IMPORT_DESCRIPTOR desc{};
            desc.OriginalFirstThunk = kRdataRva + oftOff;
            desc.Name = kRdataRva + dllNameOff;
            desc.FirstThunk = kDataRva + iatOff;
            writeAt(
                kRdataRaw + descTableOffset + i * sizeof(desc),
                desc);
        }

        nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress =
            kRdataRva + descTableOffset;
        nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size =
            descTableSize;
    }

    writeAt(0x40, nt);

    // Sections: .text (RX), .rdata (R), .data (RW)
    auto writeSection = [&](const std::size_t index,
                            const char (&name)[9],
                            const DWORD rva,
                            const DWORD raw,
                            const DWORD chars) {
        IMAGE_SECTION_HEADER sec{};
        std::memcpy(sec.Name, name, 8);
        sec.Misc.VirtualSize = kSectionSize;
        sec.VirtualAddress = rva;
        sec.SizeOfRawData = kSectionSize;
        sec.PointerToRawData = raw;
        sec.Characteristics = chars;
        writeAt(
            0x40 + sizeof(IMAGE_NT_HEADERS64) + index * sizeof(IMAGE_SECTION_HEADER),
            sec);
    };
    writeSection(0, ".text\0\0\0", kTextRva, kTextRaw,
        IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ);
    writeSection(1, ".rdata\0\0", kRdataRva, kRdataRaw,
        IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ);
    writeSection(2, ".data\0\0\0", kDataRva, kDataRaw,
        IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE);

    // .text[0]: mov r8, tag; mov rax, SyntheticDllMainTrampoline; jmp rax
    std::uint8_t entryCode[22]{};
    entryCode[0] = 0x49;
    entryCode[1] = 0xB8;
    std::memcpy(entryCode + 2, &tag, sizeof(tag));
    const auto trampolineAddr =
        reinterpret_cast<std::uint64_t>(&SyntheticDllMainTrampoline);
    entryCode[10] = 0x48;
    entryCode[11] = 0xB8;
    std::memcpy(entryCode + 12, &trampolineAddr, sizeof(trampolineAddr));
    entryCode[20] = 0xFF;
    entryCode[21] = 0xE0;
    writeBytes(kTextRaw, entryCode, sizeof(entryCode));

    // .text[0x40]: mov eax, pingValue; ret
    std::uint8_t pingCode[6]{};
    pingCode[0] = 0xB8;
    std::memcpy(pingCode + 1, &pingValue, sizeof(pingValue));
    pingCode[5] = 0xC3;
    writeBytes(kTextRaw + 0x40, pingCode, sizeof(pingCode));

    return image;
}

std::vector<std::uint8_t> ReadFileBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return {};
    }
    return std::vector<std::uint8_t>(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
}

FARPROC ReadResolvedIatEntry(
    const HMODULE module,
    const std::string_view importDllName,
    const std::string_view functionName) {
    const auto* base = reinterpret_cast<const BYTE*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto& importDir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importDir.Size == 0 || importDir.VirtualAddress == 0) {
        return nullptr;
    }
    const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
        base + importDir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* name = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(name, std::string(importDllName).c_str()) != 0) {
            continue;
        }
        const auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        const auto* thunk = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
            base + desc->FirstThunk);
        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++thunk) {
            if (IMAGE_SNAP_BY_ORDINAL64(origThunk->u1.Ordinal)) {
                continue;
            }
            const auto* ibn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                base + origThunk->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(ibn->Name),
                            std::string(functionName).c_str()) == 0) {
                return reinterpret_cast<FARPROC>(thunk->u1.Function);
            }
        }
    }
    return nullptr;
}

class MemoryPETestEnv {
public:
    MemoryPETestEnv() {
        g_syntheticState.Reset();
        MemoryPE::FreeAll();
        VFSRegistry::Clear();
        EXPECT_TRUE(VFSHooks::Initialize());
    }
    ~MemoryPETestEnv() {
        g_syntheticState.Reset();
        MemoryPE::FreeAll();
        VFSHooks::Shutdown();
        VFSRegistry::Clear();
    }
};

} // namespace

TEST(MemoryPETest, NativeImportsHaveBalancedOwnershipOnUnloadFailureAndFreeAll) {
    MemoryPETestEnv env;
    constexpr auto dll = "dbp_native_import_fixture.dll";
    ASSERT_EQ(GetModuleHandleA(dll), nullptr);
    auto load = [&](const char* name, const char* symbol) {
        const auto bytes = BuildSyntheticPe64Dll(1030, 1, {{dll, {symbol}}});
        return MemoryPE::LoadFromMemory(
            reinterpret_cast<const char*>(bytes.data()), bytes.size(), name);
    };
    ASSERT_EQ(load("BadImport.dll", "AbsentExport"), nullptr);
    EXPECT_EQ(GetModuleHandleA(dll), nullptr);
    const auto a = load("ClientA.dll", "NativeImportProbe");
    const auto b = load("ClientB.dll", "NativeImportProbe");
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    MemoryPE::UnloadModule(a);
    EXPECT_NE(GetModuleHandleA(dll), nullptr);
    MemoryPE::UnloadModule(b);
    EXPECT_EQ(GetModuleHandleA(dll), nullptr);
    ASSERT_NE(load("ClientC.dll", "NativeImportProbe"), nullptr);
    MemoryPE::FreeAll();
    EXPECT_EQ(GetModuleHandleA(dll), nullptr);
}

TEST(MemoryPETest, RepeatedLoadFromVFSDeduplicatesAcrossCaseAndPath) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "plugins/Foo.dll",
        BuildSyntheticPe64Dll(101, 0x101)));

    const HMODULE h1 = MemoryPE::LoadFromVFS("plugins\\Foo.dll");
    const HMODULE h2 = MemoryPE::LoadFromVFS("plugins/foo.dll");
    const HMODULE h3 = MemoryPE::LoadFromVFS("foo.dll");
    const HMODULE h4 = MemoryPE::LoadFromVFS("FOO.DLL");

    ASSERT_NE(h1, nullptr);
    EXPECT_EQ(h2, h1);
    EXPECT_EQ(h3, h1);
    EXPECT_EQ(h4, h1);
    EXPECT_EQ(g_syntheticState.Count(101, DLL_PROCESS_ATTACH), 1U);

    MemoryPE::UnloadModule(h1);
    MemoryPE::UnloadModule(h2);
    MemoryPE::UnloadModule(h3);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(h1));
    EXPECT_EQ(g_syntheticState.Count(101, DLL_PROCESS_DETACH), 0U);

    MemoryPE::UnloadModule(h4);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(h1));
    EXPECT_EQ(g_syntheticState.Count(101, DLL_PROCESS_DETACH), 1U);
}

TEST(MemoryPETest, LoadFromMemoryDeduplicatesByNormalizedNameAndKeepsEmptyAnonymous) {
    MemoryPETestEnv env;
    const auto bytes = BuildSyntheticPe64Dll(102, 0x102);
    ASSERT_TRUE(VFSRegistry::RegisterOwned("memmod.dll", bytes));

    const HMODULE h1 = MemoryPE::LoadFromMemory(
        reinterpret_cast<const char*>(bytes.data()),
        bytes.size(),
        "plugins\\MemMod.dll");
    const HMODULE h2 = MemoryPE::LoadFromMemory(
        reinterpret_cast<const char*>(bytes.data()),
        bytes.size(),
        "MEMMOD.DLL");
    const HMODULE h3 = MemoryPE::LoadFromVFS("memmod.dll");

    ASSERT_NE(h1, nullptr);
    EXPECT_EQ(h2, h1);
    EXPECT_EQ(h3, h1);
    EXPECT_EQ(g_syntheticState.Count(102, DLL_PROCESS_ATTACH), 1U);

    const auto anonBytes = BuildSyntheticPe64Dll(103, 0x103);
    const HMODULE a1 = MemoryPE::LoadFromMemory(
        reinterpret_cast<const char*>(anonBytes.data()),
        anonBytes.size());
    const HMODULE a2 = MemoryPE::LoadFromMemory(
        reinterpret_cast<const char*>(anonBytes.data()),
        anonBytes.size());
    ASSERT_NE(a1, nullptr);
    ASSERT_NE(a2, nullptr);
    EXPECT_NE(a1, a2);
    EXPECT_EQ(g_syntheticState.Count(103, DLL_PROCESS_ATTACH), 2U);

    MemoryPE::UnloadModule(h1);
    MemoryPE::UnloadModule(h2);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(h1));
    MemoryPE::UnloadModule(h3);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(h1));
}

TEST(MemoryPETest, RealLightMapperReusesLoadedBasic3DModule) {
    MemoryPETestEnv env;
    wchar_t exePathBuf[MAX_PATH]{};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH);
    std::filesystem::path pluginsDir =
        std::filesystem::path(DBP_TEST_SOURCE_ROOT) / "Install/Compiler/plugins";
    if (exeLen > 0 && exeLen < MAX_PATH) {
        const auto siblingPlugins =
            std::filesystem::path(exePathBuf).parent_path() / "plugins";
        std::error_code ec;
        if (std::filesystem::exists(siblingPlugins / "DBProBasic3DDebug.dll", ec) &&
            std::filesystem::exists(siblingPlugins / "LightMapper.dll", ec)) {
            pluginsDir = siblingPlugins;
        }
    }
    const auto basic3dBytes = ReadFileBytes(pluginsDir / "DBProBasic3DDebug.dll");
    const auto lightMapperBytes = ReadFileBytes(pluginsDir / "LightMapper.dll");
    ASSERT_FALSE(basic3dBytes.empty()) << "Missing DBProBasic3DDebug.dll";
    ASSERT_FALSE(lightMapperBytes.empty()) << "Missing LightMapper.dll";

    ASSERT_TRUE(VFSRegistry::RegisterOwned("DBProBasic3DDebug.dll", basic3dBytes));
    ASSERT_TRUE(VFSRegistry::RegisterOwned("LightMapper.dll", lightMapperBytes));

    const HMODULE hBasic3d = MemoryPE::LoadFromVFS("DBProBasic3DDebug.dll");
    ASSERT_NE(hBasic3d, nullptr);
    const HMODULE hLightMapper = MemoryPE::LoadFromVFS("LightMapper.dll");
    ASSERT_NE(hLightMapper, nullptr);

    const FARPROC expectedExport =
        MemoryPE::GetProcAddress(hBasic3d, "?ObjectExist@@YAHH@Z");
    ASSERT_NE(expectedExport, nullptr);
    const FARPROC resolvedIat =
        ReadResolvedIatEntry(hLightMapper, "DBProBasic3DDebug.dll", "?ObjectExist@@YAHH@Z");
    EXPECT_EQ(resolvedIat, expectedExport)
        << "LightMapper.dll bound to a duplicate copy of DBProBasic3DDebug.dll";

    // Unloading Basic3D while LightMapper still depends on it must keep Basic3D alive.
    MemoryPE::UnloadModule(hBasic3d);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hBasic3d));
    // Unloading LightMapper must now cascade-release Basic3D.
    MemoryPE::UnloadModule(hLightMapper);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hLightMapper));
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hBasic3d));
}

TEST(MemoryPETest, SharedTransitiveDependencyReusesSingleModuleAndRefcounts) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "SharedB.dll",
        BuildSyntheticPe64Dll(200, 0x200)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "AppA.dll",
        BuildSyntheticPe64Dll(201, 0x201, {{"SHAREDB.DLL", {"Ping"}}})));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "AppC.dll",
        BuildSyntheticPe64Dll(202, 0x202, {{"sharedb.dll", {"Ping"}}})));

    const HMODULE hA = MemoryPE::LoadFromVFS("AppA.dll");
    const HMODULE hC = MemoryPE::LoadFromVFS("AppC.dll");
    ASSERT_NE(hA, nullptr);
    ASSERT_NE(hC, nullptr);

    EXPECT_EQ(g_syntheticState.Count(200, DLL_PROCESS_ATTACH), 1U);
    const FARPROC pingFromA = ReadResolvedIatEntry(hA, "SHAREDB.DLL", "Ping");
    const FARPROC pingFromC = ReadResolvedIatEntry(hC, "sharedb.dll", "Ping");
    ASSERT_NE(pingFromA, nullptr);
    EXPECT_EQ(pingFromA, pingFromC);

    const HMODULE hB = MemoryPE::LoadFromVFS("SharedB.dll");
    ASSERT_NE(hB, nullptr);
    EXPECT_EQ(g_syntheticState.Count(200, DLL_PROCESS_ATTACH), 1U);
    EXPECT_EQ(MemoryPE::GetProcAddress(hB, "Ping"), pingFromA);

    MemoryPE::UnloadModule(hB);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hB));
    MemoryPE::UnloadModule(hA);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hA));
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hB));
    EXPECT_EQ(g_syntheticState.Count(200, DLL_PROCESS_DETACH), 0U);

    MemoryPE::UnloadModule(hC);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hC));
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hB));
    EXPECT_EQ(g_syntheticState.Count(200, DLL_PROCESS_DETACH), 1U);
}

TEST(MemoryPETest, PartialLoadFailureRollsBackDependenciesWithoutPoisoningCache) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "DepB.dll",
        BuildSyntheticPe64Dll(300, 0x300)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "FailA.dll",
        BuildSyntheticPe64Dll(
            301,
            0x301,
            {{"DepB.dll", {"Ping"}}, {"MissingC.dll", {"Ping"}}})));

    EXPECT_EQ(MemoryPE::LoadFromVFS("FailA.dll"), nullptr);
    EXPECT_EQ(g_syntheticState.Count(300, DLL_PROCESS_ATTACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(300, DLL_PROCESS_DETACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(301, DLL_PROCESS_ATTACH), 0U);

    // Register MissingC.dll and confirm FailA.dll was not poisoned in the cache.
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "MissingC.dll",
        BuildSyntheticPe64Dll(302, 0x302)));
    const HMODULE hA = MemoryPE::LoadFromVFS("FailA.dll");
    ASSERT_NE(hA, nullptr);
    EXPECT_EQ(g_syntheticState.Count(300, DLL_PROCESS_ATTACH), 2U);
    EXPECT_EQ(g_syntheticState.Count(302, DLL_PROCESS_ATTACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(301, DLL_PROCESS_ATTACH), 1U);

    MemoryPE::UnloadModule(hA);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hA));
    EXPECT_EQ(g_syntheticState.Count(300, DLL_PROCESS_DETACH), 2U);
    EXPECT_EQ(g_syntheticState.Count(302, DLL_PROCESS_DETACH), 1U);
}

TEST(MemoryPETest, FreeAllDetachesDependentsBeforeDependencies) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "OrderB.dll",
        BuildSyntheticPe64Dll(400, 0x400)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "OrderA.dll",
        BuildSyntheticPe64Dll(401, 0x401, {{"OrderB.dll", {"Ping"}}})));

    // Load dependent first so it transitively loads OrderB.dll.
    const HMODULE hA = MemoryPE::LoadFromVFS("OrderA.dll");
    ASSERT_NE(hA, nullptr);
    MemoryPE::FreeAll();

    const auto aDetach = g_syntheticState.FirstIndex(401, DLL_PROCESS_DETACH);
    const auto bDetach = g_syntheticState.FirstIndex(400, DLL_PROCESS_DETACH);
    ASSERT_TRUE(aDetach.has_value());
    ASSERT_TRUE(bDetach.has_value());
    EXPECT_LT(*aDetach, *bDetach)
        << "OrderA.dll must detach before its dependency OrderB.dll";
}

TEST(MemoryPETest, CircularImportsDoNotRecurseDeadlockOrLeak) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "CycleA.dll",
        BuildSyntheticPe64Dll(500, 0x500, {{"CycleB.dll", {"Ping"}}})));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "CycleB.dll",
        BuildSyntheticPe64Dll(501, 0x501, {{"CycleA.dll", {"Ping"}}})));

    const HMODULE hA = MemoryPE::LoadFromVFS("CycleA.dll");
    ASSERT_NE(hA, nullptr);
    EXPECT_EQ(g_syntheticState.Count(500, DLL_PROCESS_ATTACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(501, DLL_PROCESS_ATTACH), 1U);

    const FARPROC pingA = MemoryPE::GetProcAddress(hA, "Ping");
    const FARPROC pingBFromA = ReadResolvedIatEntry(hA, "CycleB.dll", "Ping");
    ASSERT_NE(pingA, nullptr);
    ASSERT_NE(pingBFromA, nullptr);

    const HMODULE hB = MemoryPE::LoadFromVFS("CycleB.dll");
    ASSERT_NE(hB, nullptr);
    EXPECT_EQ(ReadResolvedIatEntry(hB, "CycleA.dll", "Ping"), pingA);
    EXPECT_EQ(MemoryPE::GetProcAddress(hB, "Ping"), pingBFromA);

    MemoryPE::UnloadModule(hB);
    MemoryPE::UnloadModule(hA);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hA));
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hB));
    EXPECT_EQ(g_syntheticState.Count(500, DLL_PROCESS_DETACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(501, DLL_PROCESS_DETACH), 1U);
}

TEST(MemoryPETest, DllMainCanLoadOtherAndSameModuleWithoutDeadlock) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "Child.dll",
        BuildSyntheticPe64Dll(601, 0x601)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "Parent.dll",
        BuildSyntheticPe64Dll(600, 0x600)));

    HMODULE selfFromDllMain = nullptr;
    HMODULE childFromDllMain = nullptr;
    g_syntheticState.onDllMain = [&](const HINSTANCE module, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 600 && reason == DLL_PROCESS_ATTACH) {
            selfFromDllMain = Hook_LoadLibraryA("Parent.dll");
            childFromDllMain = Hook_LoadLibraryA("Child.dll");
            EXPECT_EQ(selfFromDllMain, module);
        }
        return TRUE;
    };

    const HMODULE hParent = MemoryPE::LoadFromVFS("Parent.dll");
    ASSERT_NE(hParent, nullptr);
    EXPECT_EQ(selfFromDllMain, hParent);
    ASSERT_NE(childFromDllMain, nullptr);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(childFromDllMain));
    EXPECT_EQ(g_syntheticState.Count(600, DLL_PROCESS_ATTACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(601, DLL_PROCESS_ATTACH), 1U);

    MemoryPE::FreeAll();
    const auto parentDetach = g_syntheticState.FirstIndex(600, DLL_PROCESS_DETACH);
    const auto childDetach = g_syntheticState.FirstIndex(601, DLL_PROCESS_DETACH);
    ASSERT_TRUE(parentDetach.has_value());
    ASSERT_TRUE(childDetach.has_value());
    EXPECT_LT(*parentDetach, *childDetach);
}

TEST(MemoryPETest, ConcurrentLoadsMapModuleOnceAndRefcountAllCallers) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "Concurrent.dll",
        BuildSyntheticPe64Dll(700, 0x700)));

    std::atomic<bool> enteredDllMain{false};
    g_syntheticState.onDllMain = [&](HINSTANCE, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 700 && reason == DLL_PROCESS_ATTACH) {
            enteredDllMain.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return TRUE;
    };

    constexpr std::size_t kThreads = 8;
    std::latch start(kThreads);
    std::vector<std::future<HMODULE>> futures;
    futures.reserve(kThreads);
    for (std::size_t i = 0; i < kThreads; ++i) {
        futures.push_back(std::async(std::launch::async, [&start] {
            start.arrive_and_wait();
            return MemoryPE::LoadFromVFS("Concurrent.dll");
        }));
    }

    std::vector<HMODULE> handles;
    for (auto& f : futures) {
        handles.push_back(f.get());
    }
    ASSERT_NE(handles.front(), nullptr);
    for (const HMODULE handle : handles) {
        EXPECT_EQ(handle, handles.front());
    }
    EXPECT_EQ(g_syntheticState.Count(700, DLL_PROCESS_ATTACH), 1U);

    for (std::size_t i = 0; i + 1 < handles.size(); ++i) {
        MemoryPE::UnloadModule(handles[i]);
        EXPECT_TRUE(MemoryPE::IsMemoryModule(handles.front()));
    }
    MemoryPE::UnloadModule(handles.back());
    EXPECT_FALSE(MemoryPE::IsMemoryModule(handles.front()));
    EXPECT_EQ(g_syntheticState.Count(700, DLL_PROCESS_DETACH), 1U);
}

TEST(MemoryPETest, UnicodeNfcAndCaseInsensitiveBasenameReuse) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "plugins/e\xCC\x81lite.dll",
        BuildSyntheticPe64Dll(800, 0x800)));

    const HMODULE h1 = MemoryPE::LoadFromVFS("plugins/e\xCC\x81lite.dll");
    const HMODULE h2 = MemoryPE::LoadFromVFS("\xC3\x89LITE.DLL");
    ASSERT_NE(h1, nullptr);
    EXPECT_EQ(h2, h1);
    EXPECT_EQ(g_syntheticState.Count(800, DLL_PROCESS_ATTACH), 1U);

    MemoryPE::UnloadModule(h1);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(h1));
    MemoryPE::UnloadModule(h2);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(h1));
}

TEST(MemoryPETest, FreeAllWaitsForConcurrentLoadAndLeavesNoOrphan) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "FreeAllDep.dll",
        BuildSyntheticPe64Dll(900, 0x900)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "FreeAllSlowParent.dll",
        BuildSyntheticPe64Dll(901, 0x901, {{"FreeAllDep.dll", {"Ping"}}})));

    std::atomic<bool> enteredAttach{false};
    std::atomic<bool> allowFinish{false};
    std::atomic<bool> freeAllReturned{false};
    g_syntheticState.onDllMain = [&](HINSTANCE, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 901 && reason == DLL_PROCESS_ATTACH) {
            enteredAttach.store(true, std::memory_order_release);
            while (!allowFinish.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return TRUE;
    };

    auto loadFuture = std::async(std::launch::async, [] {
        return MemoryPE::LoadFromVFS("FreeAllSlowParent.dll");
    });

    while (!enteredAttach.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    auto freeFuture = std::async(std::launch::async, [&freeAllReturned] {
        MemoryPE::FreeAll();
        freeAllReturned.store(true, std::memory_order_release);
    });

    // Give FreeAll() a chance to tear down prematurely if it skips Loading entries.
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const bool freeAllReturnedEarly =
        freeAllReturned.load(std::memory_order_acquire);
    const std::size_t depDetachedWhileParentLoading =
        g_syntheticState.Count(900, DLL_PROCESS_DETACH);

    allowFinish.store(true, std::memory_order_release);
    const HMODULE hParent = loadFuture.get();
    freeFuture.get();

    EXPECT_FALSE(freeAllReturnedEarly)
        << "FreeAll() returned while FreeAllSlowParent.dll was still loading";
    EXPECT_EQ(depDetachedWhileParentLoading, 0U)
        << "FreeAll() detached FreeAllDep.dll while its dependent was still in DllMain";
    ASSERT_NE(hParent, nullptr);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hParent))
        << "FreeAllSlowParent.dll was orphaned in g_memoryModules after FreeAll()";
    EXPECT_EQ(g_syntheticState.Count(901, DLL_PROCESS_DETACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(900, DLL_PROCESS_DETACH), 1U);

    const auto parentDetach = g_syntheticState.FirstIndex(901, DLL_PROCESS_DETACH);
    const auto depDetach = g_syntheticState.FirstIndex(900, DLL_PROCESS_DETACH);
    ASSERT_TRUE(parentDetach.has_value());
    ASSERT_TRUE(depDetach.has_value());
    EXPECT_LT(*parentDetach, *depDetach);

    // Reloading afterwards must succeed cleanly and deduplicate.
    const HMODULE hReload1 = MemoryPE::LoadFromVFS("FreeAllSlowParent.dll");
    const HMODULE hReload2 = MemoryPE::LoadFromVFS("FreeAllSlowParent.dll");
    ASSERT_NE(hReload1, nullptr);
    EXPECT_EQ(hReload1, hReload2);
    EXPECT_EQ(g_syntheticState.Count(901, DLL_PROCESS_ATTACH), 2U);
}

TEST(MemoryPETest, FreeAllDuringSameThreadDllMainPreservesLoadingEntry) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "PriorLoaded.dll",
        BuildSyntheticPe64Dll(910, 0x910)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "SelfFreeAll.dll",
        BuildSyntheticPe64Dll(911, 0x911)));

    const HMODULE hPrior = MemoryPE::LoadFromVFS("PriorLoaded.dll");
    ASSERT_NE(hPrior, nullptr);

    g_syntheticState.onDllMain = [&](HINSTANCE, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 911 && reason == DLL_PROCESS_ATTACH) {
            MemoryPE::FreeAll();
        }
        return TRUE;
    };

    const HMODULE hSelf1 = MemoryPE::LoadFromVFS("SelfFreeAll.dll");
    ASSERT_NE(hSelf1, nullptr);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hPrior));
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hSelf1));

    // Must NOT be orphaned from g_modulesByKey after same-thread FreeAll().
    const HMODULE hSelf2 = MemoryPE::LoadFromVFS("SelfFreeAll.dll");
    EXPECT_EQ(hSelf2, hSelf1);
    EXPECT_EQ(g_syntheticState.Count(911, DLL_PROCESS_ATTACH), 1U);
}

TEST(MemoryPETest, RejectsMalformedPeHeadersRelocationsAndImports) {
    MemoryPETestEnv env;

    // 1. Truncated inputs between sizeof(IMAGE_DOS_HEADER) and DOS+NT64 headers
    {
        std::vector<std::uint8_t> tiny64(sizeof(IMAGE_DOS_HEADER), 0);
        IMAGE_DOS_HEADER dos{};
        dos.e_magic = IMAGE_DOS_SIGNATURE;
        dos.e_lfanew = 0x40;
        std::memcpy(tiny64.data(), &dos, sizeof(dos));
        EXPECT_EQ(
            MemoryPE::LoadFromMemory(
                reinterpret_cast<const char*>(tiny64.data()),
                tiny64.size(),
                "tiny64.dll"),
            nullptr);

        std::vector<std::uint8_t> tiny128(128, 0);
        std::memcpy(tiny128.data(), &dos, sizeof(dos));
        EXPECT_EQ(
            MemoryPE::LoadFromMemory(
                reinterpret_cast<const char*>(tiny128.data()),
                tiny128.size(),
                "tiny128.dll"),
            nullptr);
    }

    // 2. SizeOfHeaders > SizeOfImage
    {
        auto img = BuildSyntheticPe64Dll(1001, 1);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(img.data() + 0x40);
        nt->OptionalHeader.SizeOfHeaders = 0x5000;
        nt->OptionalHeader.SizeOfImage = 0x4000;
        EXPECT_EQ(
            MemoryPE::LoadFromMemory(
                reinterpret_cast<const char*>(img.data()),
                img.size(),
                "badheaders.dll"),
            nullptr);
    }

    // 3. SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64)
    {
        auto img = BuildSyntheticPe64Dll(1002, 1);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(img.data() + 0x40);
        nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64) - 8;
        EXPECT_EQ(
            MemoryPE::LoadFromMemory(
                reinterpret_cast<const char*>(img.data()),
                img.size(),
                "badopt.dll"),
            nullptr);
    }

    // 4. Section overlapping destNtHeaders
    {
        auto img = BuildSyntheticPe64Dll(1003, 1);
        auto* sec = reinterpret_cast<IMAGE_SECTION_HEADER*>(
            img.data() + 0x40 + sizeof(IMAGE_NT_HEADERS64));
        sec->VirtualAddress = 0x40;
        EXPECT_EQ(
            MemoryPE::LoadFromMemory(
                reinterpret_cast<const char*>(img.data()),
                img.size(),
                "overlapnt.dll"),
            nullptr);
    }

    // 5. Relocation VirtualAddress + offset 32-bit wraparound
    {
        auto img = BuildSyntheticPe64Dll(1004, 1);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(img.data() + 0x40);
        constexpr DWORD kRelocRva = 0x3200;
        constexpr DWORD kRelocRaw = 0x2400;
        IMAGE_BASE_RELOCATION reloc{};
        reloc.VirtualAddress = 0xFFFFF800U;
        reloc.SizeOfBlock = sizeof(IMAGE_BASE_RELOCATION) + sizeof(WORD);
        const WORD entry = static_cast<WORD>((IMAGE_REL_BASED_DIR64 << 12) | 0x0FFFU);
        std::memcpy(img.data() + kRelocRaw, &reloc, sizeof(reloc));
        std::memcpy(img.data() + kRelocRaw + sizeof(reloc), &entry, sizeof(entry));
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress =
            kRelocRva;
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].Size =
            reloc.SizeOfBlock;
        EXPECT_EQ(
            MemoryPE::LoadFromMemory(
                reinterpret_cast<const char*>(img.data()),
                img.size(),
                "wrapreloc.dll"),
            nullptr);
    }

    // 6. Truncated FirstThunk at very end of image
    {
        auto img = BuildSyntheticPe64Dll(1005, 1, {{"kernel32.dll", {"GetTickCount"}}});
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(img.data() + 0x40);
        const auto& impDir =
            nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        // Map descriptor RVA to raw (.rdata: RVA 0x2000 -> raw 0x1200)
        const std::size_t descRaw = 0x1200 + (impDir.VirtualAddress - 0x2000);
        auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(img.data() + descRaw);
        desc->FirstThunk = nt->OptionalHeader.SizeOfImage - 2;
        EXPECT_EQ(
            MemoryPE::LoadFromMemory(
                reinterpret_cast<const char*>(img.data()),
                img.size(),
                "badthunk.dll"),
            nullptr);
    }
}

TEST(MemoryPETest, RejectsForwardedAndZeroRvaAndOutOfBoundsExports) {
    MemoryPETestEnv env;

    // 1. Forwarded export (function RVA inside export directory range)
    {
        auto img = BuildSyntheticPe64Dll(1010, 1);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(img.data() + 0x40);
        auto& expDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        constexpr DWORD kForwarderOffset = 0x70;
        const char forwarder[] = "KERNEL32.GetTickCount";
        std::memcpy(img.data() + 0x1200 + kForwarderOffset, forwarder, sizeof(forwarder));
        const DWORD forwarderRva = 0x2000 + kForwarderOffset;
        std::memcpy(img.data() + 0x1200 + 0x40, &forwarderRva, sizeof(forwarderRva));
        expDir.Size = 0x100; // Covers forwarderRva (0x2070)
        const HMODULE h = MemoryPE::LoadFromMemory(
            reinterpret_cast<const char*>(img.data()),
            img.size(),
            "fwd.dll");
        ASSERT_NE(h, nullptr);
        EXPECT_EQ(MemoryPE::GetProcAddress(h, "Ping"), nullptr);
        EXPECT_EQ(
            MemoryPE::GetProcAddress(h, reinterpret_cast<LPCSTR>(static_cast<std::uintptr_t>(1))),
            nullptr);
        MemoryPE::UnloadModule(h);
    }

    // 2. Zero RVA export via ordinal
    {
        auto img = BuildSyntheticPe64Dll(1011, 1);
        const DWORD zeroRva = 0;
        std::memcpy(img.data() + 0x1200 + 0x40, &zeroRva, sizeof(zeroRva));
        const HMODULE h = MemoryPE::LoadFromMemory(
            reinterpret_cast<const char*>(img.data()),
            img.size(),
            "zerorva.dll");
        ASSERT_NE(h, nullptr);
        EXPECT_EQ(
            MemoryPE::GetProcAddress(h, reinterpret_cast<LPCSTR>(static_cast<std::uintptr_t>(1))),
            nullptr);
        MemoryPE::UnloadModule(h);
    }

    // 3. Out-of-bounds AddressOfNames table & NumberOfRvaAndSizes == 0
    {
        auto img = BuildSyntheticPe64Dll(1012, 1);
        auto* exp = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(img.data() + 0x1200);
        exp->AddressOfNames = 0x3FFC;
        const HMODULE h = MemoryPE::LoadFromMemory(
            reinterpret_cast<const char*>(img.data()),
            img.size(),
            "oobexp.dll");
        ASSERT_NE(h, nullptr);
        EXPECT_EQ(MemoryPE::GetProcAddress(h, "Ping"), nullptr);
        MemoryPE::UnloadModule(h);
    }

    // 4. NumberOfRvaAndSizes == 0 (no export directory indexed)
    {
        auto img = BuildSyntheticPe64Dll(1013, 1);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(img.data() + 0x40);
        nt->OptionalHeader.NumberOfRvaAndSizes = 0;
        const HMODULE h = MemoryPE::LoadFromMemory(
            reinterpret_cast<const char*>(img.data()),
            img.size(),
            "norvas.dll");
        ASSERT_NE(h, nullptr);
        EXPECT_EQ(MemoryPE::GetProcAddress(h, "Ping"), nullptr);
        MemoryPE::UnloadModule(h);
    }
}

TEST(MemoryPETest, SameThreadFreeAllPreservesTransitiveDependencies) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "UnrelatedPrior.dll",
        BuildSyntheticPe64Dll(1100, 0x1100)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "SelfSubDep.dll",
        BuildSyntheticPe64Dll(1101, 0x1101)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "SelfDep.dll",
        BuildSyntheticPe64Dll(1102, 0x1102, {{"SelfSubDep.dll", {"Ping"}}})));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "SelfRoot.dll",
        BuildSyntheticPe64Dll(1103, 0x1103, {{"SelfDep.dll", {"Ping"}}})));

    const HMODULE hPrior = MemoryPE::LoadFromVFS("UnrelatedPrior.dll");
    ASSERT_NE(hPrior, nullptr);

    g_syntheticState.onDllMain = [&](HINSTANCE, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 1103 && reason == DLL_PROCESS_ATTACH) {
            MemoryPE::FreeAll();
            EXPECT_EQ(g_syntheticState.Count(1102, DLL_PROCESS_DETACH), 0U)
                << "FreeAll() detached SelfDep.dll while SelfRoot.dll was loading";
            EXPECT_EQ(g_syntheticState.Count(1101, DLL_PROCESS_DETACH), 0U)
                << "FreeAll() detached SelfSubDep.dll while SelfRoot.dll was loading";
        }
        return TRUE;
    };

    const HMODULE hRoot = MemoryPE::LoadFromVFS("SelfRoot.dll");
    ASSERT_NE(hRoot, nullptr);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hPrior));
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hRoot));
    EXPECT_EQ(g_syntheticState.Count(1102, DLL_PROCESS_DETACH), 0U);
    EXPECT_EQ(g_syntheticState.Count(1101, DLL_PROCESS_DETACH), 0U);

    MemoryPE::UnloadModule(hRoot);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hRoot));
    EXPECT_EQ(g_syntheticState.Count(1102, DLL_PROCESS_DETACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(1101, DLL_PROCESS_DETACH), 1U);
}

TEST(MemoryPETest, MutualTwoThreadDllMainFreeAllDoesNotDeadlock) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "MutualA.dll",
        BuildSyntheticPe64Dll(1201, 0x1201)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "MutualB.dll",
        BuildSyntheticPe64Dll(1202, 0x1202)));

    std::latch bothInDllMain(2);
    g_syntheticState.onDllMain = [&](HINSTANCE, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if ((tag == 1201 || tag == 1202) && reason == DLL_PROCESS_ATTACH) {
            bothInDllMain.arrive_and_wait();
            MemoryPE::FreeAll();
        }
        return TRUE;
    };

    auto fA = std::async(std::launch::async, [] {
        return MemoryPE::LoadFromVFS("MutualA.dll");
    });
    auto fB = std::async(std::launch::async, [] {
        return MemoryPE::LoadFromVFS("MutualB.dll");
    });

    ASSERT_EQ(fA.wait_for(std::chrono::seconds(5)), std::future_status::ready)
        << "Deadlock between MutualA and MutualB calling FreeAll()";
    ASSERT_EQ(fB.wait_for(std::chrono::seconds(5)), std::future_status::ready)
        << "Deadlock between MutualA and MutualB calling FreeAll()";
    const HMODULE hA = fA.get();
    const HMODULE hB = fB.get();
    ASSERT_NE(hA, nullptr);
    ASSERT_NE(hB, nullptr);
    // Whichever thread's FreeAll() finished last may legitimately unload the other
    // module once it has exited Loading; verify consistent state and no duplicate detach.
    EXPECT_EQ(
        MemoryPE::IsMemoryModule(hA),
        g_syntheticState.Count(1201, DLL_PROCESS_DETACH) == 0U);
    EXPECT_EQ(
        MemoryPE::IsMemoryModule(hB),
        g_syntheticState.Count(1202, DLL_PROCESS_DETACH) == 0U);
    EXPECT_LE(g_syntheticState.Count(1201, DLL_PROCESS_DETACH), 1U);
    EXPECT_LE(g_syntheticState.Count(1202, DLL_PROCESS_DETACH), 1U);
    MemoryPE::FreeAll();
    EXPECT_EQ(g_syntheticState.Count(1201, DLL_PROCESS_DETACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(1202, DLL_PROCESS_DETACH), 1U);
}

TEST(MemoryPETest, CycleUnloadKeepsTargetAliveWhileBackEdgeDependentSurvives) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "CycleExtA.dll",
        BuildSyntheticPe64Dll(1301, 0x1301, {{"CycleExtB.dll", {"Ping"}}})));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "CycleExtB.dll",
        BuildSyntheticPe64Dll(1302, 0x1302, {{"CycleExtA.dll", {"Ping"}}})));

    const HMODULE hA = MemoryPE::LoadFromVFS("CycleExtA.dll");
    const HMODULE hB = MemoryPE::LoadFromVFS("CycleExtB.dll");
    ASSERT_NE(hA, nullptr);
    ASSERT_NE(hB, nullptr);

    // External caller still holds hB, so hA must stay mapped until hB unloads too.
    MemoryPE::UnloadModule(hA);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hA));
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hB));
    EXPECT_EQ(g_syntheticState.Count(1301, DLL_PROCESS_DETACH), 0U);
    EXPECT_EQ(g_syntheticState.Count(1302, DLL_PROCESS_DETACH), 0U);

    // Once hB releases its external ref, both CycleExtB and pinned CycleExtA unload cleanly.
    MemoryPE::UnloadModule(hB);
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hA));
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hB));
    EXPECT_EQ(g_syntheticState.Count(1301, DLL_PROCESS_DETACH), 1U);
    EXPECT_EQ(g_syntheticState.Count(1302, DLL_PROCESS_DETACH), 1U);
    const auto bDetach = g_syntheticState.FirstIndex(1302, DLL_PROCESS_DETACH);
    const auto aDetach = g_syntheticState.FirstIndex(1301, DLL_PROCESS_DETACH);
    ASSERT_TRUE(bDetach.has_value());
    ASSERT_TRUE(aDetach.has_value());
    EXPECT_LT(*bDetach, *aDetach);
}

TEST(MemoryPETest, RollbackDetachesDepsBeforeReleasingFailedModuleAndHandlesDetachException) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "RollDep.dll",
        BuildSyntheticPe64Dll(1401, 0x1401)));
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "RollFail.dll",
        BuildSyntheticPe64Dll(1402, 0x1402, {{"RollDep.dll", {"Ping"}}})));

    bool rollFailStillMappedDuringDepDetach = false;
    HMODULE capturedFailHandle = nullptr;
    g_syntheticState.onDllMain = [&](const HINSTANCE module, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 1402 && reason == DLL_PROCESS_ATTACH) {
            capturedFailHandle = module;
            return FALSE;
        }
        if (tag == 1401 && reason == DLL_PROCESS_DETACH) {
            rollFailStillMappedDuringDepDetach =
                capturedFailHandle != nullptr &&
                MemoryPE::InspectAddress(capturedFailHandle).has_value();
        }
        return TRUE;
    };

    EXPECT_EQ(MemoryPE::LoadFromVFS("RollFail.dll"), nullptr);
    EXPECT_TRUE(rollFailStillMappedDuringDepDetach)
        << "RollDep.dll must detach while RollFail.dll is still mapped during Rollback";
    EXPECT_EQ(g_syntheticState.Count(1401, DLL_PROCESS_DETACH), 1U);
    EXPECT_FALSE(MemoryPE::InspectAddress(capturedFailHandle).has_value());
    EXPECT_FALSE(MemoryPE::IsMemoryModule(capturedFailHandle));

    // Verify exception thrown during DLL_PROCESS_DETACH does not stick state at Unloading.
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "ThrowDetach.dll",
        BuildSyntheticPe64Dll(1403, 0x1403)));
    g_syntheticState.onDllMain = [&](HINSTANCE, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 1403 && reason == DLL_PROCESS_DETACH) {
            throw std::runtime_error("synthetic detach failure");
        }
        return TRUE;
    };
    const HMODULE hThrow = MemoryPE::LoadFromVFS("ThrowDetach.dll");
    ASSERT_NE(hThrow, nullptr);
    EXPECT_NO_THROW(MemoryPE::UnloadModule(hThrow));
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hThrow));
}

TEST(MemoryPETest, GetProcAddressRejectsOtherThreadsLoadingModule) {
    MemoryPETestEnv env;
    ASSERT_TRUE(VFSRegistry::RegisterOwned(
        "HalfInit.dll",
        BuildSyntheticPe64Dll(1501, 0x1501)));

    std::atomic<HMODULE> loadingHandle{nullptr};
    std::atomic<bool> allowFinish{false};
    g_syntheticState.onDllMain = [&](const HINSTANCE module, const DWORD reason, const std::uint64_t tag) -> BOOL {
        if (tag == 1501 && reason == DLL_PROCESS_ATTACH) {
            // Same thread must still be able to resolve its own exports.
            EXPECT_NE(MemoryPE::GetProcAddress(module, "Ping"), nullptr);
            loadingHandle.store(module, std::memory_order_release);
            while (!allowFinish.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return TRUE;
    };

    auto loader = std::async(std::launch::async, [] {
        return MemoryPE::LoadFromVFS("HalfInit.dll");
    });

    while (loadingHandle.load(std::memory_order_acquire) == nullptr) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const HMODULE hLoading = loadingHandle.load(std::memory_order_acquire);
    EXPECT_EQ(MemoryPE::GetProcAddress(hLoading, "Ping"), nullptr)
        << "Other thread must not resolve exports from a module still in Loading state";
    EXPECT_FALSE(MemoryPE::IsMemoryModule(hLoading));

    allowFinish.store(true, std::memory_order_release);
    const HMODULE hDone = loader.get();
    ASSERT_EQ(hDone, hLoading);
    EXPECT_TRUE(MemoryPE::IsMemoryModule(hDone));
    EXPECT_NE(MemoryPE::GetProcAddress(hDone, "Ping"), nullptr);
}
