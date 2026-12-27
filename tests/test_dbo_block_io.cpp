#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "DBOBlockIO.h"

namespace
{
class TempDir
{
public:
    TempDir()
    {
        auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
            ("dbp_dbo_io_test_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }

    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

TEST(DBOBlockIOTest, RejectsInvalidLoadArguments)
{
    DWORD_PTR block = 123;
    DWORD size = 456;
    EXPECT_FALSE(dbo_io::LoadBlockFile(nullptr, &block, &size));
    EXPECT_EQ(block, 0u);
    EXPECT_EQ(size, 0u);

    EXPECT_FALSE(dbo_io::LoadBlockFile("", &block, &size));
    EXPECT_FALSE(dbo_io::LoadBlockFile("unused.dbo", nullptr, &size));
    EXPECT_FALSE(dbo_io::LoadBlockFile("unused.dbo", &block, nullptr));
}

TEST(DBOBlockIOTest, RejectsMissingFile)
{
    TempDir tmp;
    const auto missing = (tmp.path() / "does_not_exist.dbo").string();
    DWORD_PTR block = 1;
    DWORD size = 1;
    EXPECT_FALSE(dbo_io::LoadBlockFile(missing.c_str(), &block, &size));
    EXPECT_EQ(block, 0u);
    EXPECT_EQ(size, 0u);
}

TEST(DBOBlockIOTest, RejectsEmptyFile)
{
    TempDir tmp;
    const auto empty = tmp.path() / "empty.dbo";
    {
        std::ofstream out(empty, std::ios::binary);
    }
    DWORD_PTR block = 1;
    DWORD size = 1;
    EXPECT_FALSE(dbo_io::LoadBlockFile(empty.string().c_str(), &block, &size));
    EXPECT_EQ(block, 0u);
    EXPECT_EQ(size, 0u);
}

TEST(DBOBlockIOTest, RejectsInvalidSaveArguments)
{
    const char payload[] = "dbo";
    EXPECT_FALSE(dbo_io::SaveBlockFile(nullptr, reinterpret_cast<DWORD_PTR>(payload), 3));
    EXPECT_FALSE(dbo_io::SaveBlockFile("", reinterpret_cast<DWORD_PTR>(payload), 3));
    EXPECT_FALSE(dbo_io::SaveBlockFile("out.dbo", 0, 3));
    EXPECT_FALSE(dbo_io::SaveBlockFile("out.dbo", reinterpret_cast<DWORD_PTR>(payload), 0));
}

TEST(DBOBlockIOTest, SaveFailsWhenTargetFileIsLocked)
{
    TempDir tmp;
    const auto locked = tmp.path() / "locked.dbo";
    {
        std::ofstream out(locked, std::ios::binary);
        out << "initial";
    }
    HANDLE hLock = CreateFileA(
        locked.string().c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    ASSERT_NE(hLock, INVALID_HANDLE_VALUE);

    const char payload[] = "replacement";
    const bool ok = dbo_io::SaveBlockFile(
        locked.string().c_str(),
        reinterpret_cast<DWORD_PTR>(payload),
        static_cast<DWORD>(sizeof(payload) - 1));
    CloseHandle(hLock);
    EXPECT_FALSE(ok);
}

TEST(DBOBlockIOTest, SaveFailsWhenParentDirectoryMissing)
{
    TempDir tmp;
    const auto missingParent = (tmp.path() / "no_such_dir" / "out.dbo").string();
    const char payload[] = "abc";
    EXPECT_FALSE(dbo_io::SaveBlockFile(missingParent.c_str(), reinterpret_cast<DWORD_PTR>(payload), 3));
}

TEST(DBOBlockIOTest, RoundTripsMultiChunkBufferAndOverwritesExistingFile)
{
    TempDir tmp;
    const auto filePath = (tmp.path() / "roundtrip.dbo").string();
    std::vector<uint8_t> first(131072);
    for (size_t i = 0; i < first.size(); ++i)
        first[i] = static_cast<uint8_t>((i * 31u + 17u) & 0xFFu);

    ASSERT_TRUE(dbo_io::SaveBlockFile(
        filePath.c_str(),
        reinterpret_cast<DWORD_PTR>(first.data()),
        static_cast<DWORD>(first.size())));

    const std::vector<uint8_t> second = {'M', 'A', 'G', 'I', 'C', 'D', 'B', 'O', 1, 2, 3, 4};
    ASSERT_TRUE(dbo_io::SaveBlockFile(
        filePath.c_str(),
        reinterpret_cast<DWORD_PTR>(second.data()),
        static_cast<DWORD>(second.size())));

    DWORD_PTR loaded = 0;
    DWORD loadedSize = 0;
    ASSERT_TRUE(dbo_io::LoadBlockFile(filePath.c_str(), &loaded, &loadedSize));
    ASSERT_EQ(loadedSize, static_cast<DWORD>(second.size()));
    ASSERT_NE(loaded, 0u);
    EXPECT_EQ(std::memcmp(reinterpret_cast<const void*>(loaded), second.data(), second.size()), 0);
    delete[] reinterpret_cast<char*>(loaded);
}
} // namespace
