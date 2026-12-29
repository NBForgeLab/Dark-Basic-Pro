#include "MemoryPEKey.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>

namespace dbp::memory_pe {

std::string AsciiLower(std::string_view value) {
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

std::string CanonicalModuleKey(std::string_view name) {
    const auto sep = name.find_last_of("\\/");
    const std::string_view basename =
        sep == std::string_view::npos ? name : name.substr(sep + 1);
    if (basename.empty() || basename == "." || basename == "..") {
        return {};
    }

    const bool isAllAscii = std::all_of(
        basename.begin(),
        basename.end(),
        [](const unsigned char ch) { return ch < 0x80U; });
    if (isAllAscii ||
        basename.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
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

} // namespace dbp::memory_pe
