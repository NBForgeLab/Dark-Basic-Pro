#include <windows.h>
#include <psapi.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "psapi.lib")

namespace {

struct Options {
    std::wstring exePath;
    std::wstring cwd;
    std::wstring extraArgs;
    DWORD timeoutMs = 6000;
    bool requireXAudio2 = false;
    bool allowNoMempe = false;
    bool forbidDsound = true;
    bool printModules = false;
};

struct UniqueHandle {
    HANDLE value = nullptr;
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) : value(h) {}
    ~UniqueHandle() {
        if (value && value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
};

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c + ('a' - 'A'));
        }
    }
    return s;
}

std::wstring ToLowerWideAscii(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') {
            c = static_cast<wchar_t>(c + (L'a' - L'A'));
        }
    }
    return s;
}

std::string BaseNameUtf8(const std::string& path) {
    const size_t pos = path.find_last_of("\\/");
    return (pos == std::string::npos) ? path : path.substr(pos + 1);
}

std::wstring BaseNameWide(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

bool EndsWithWide(const std::wstring& value, const std::wstring& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

void TrimTrailingNewlines(std::string& s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
        s.pop_back();
    }
}

std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(),
                                           static_cast<int>(ws.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    const int written = WideCharToMultiByte(CP_UTF8, 0, ws.data(),
                                            static_cast<int>(ws.size()),
                                            out.data(), needed, nullptr, nullptr);
    if (written <= 0) {
        return {};
    }
    out.resize(static_cast<size_t>(written));
    return out;
}

std::string AcpToUtf8(const char* data, size_t len) {
    if (!data || len == 0) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_ACP, 0, data, static_cast<int>(len), nullptr, 0);
    if (needed <= 0) {
        return std::string(data, len);
    }
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    const int converted = MultiByteToWideChar(CP_ACP, 0, data, static_cast<int>(len),
                                              wide.data(), needed);
    if (converted <= 0) {
        return std::string(data, len);
    }
    wide.resize(static_cast<size_t>(converted));
    return WideToUtf8(wide);
}

std::wstring ParentDirectory(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return L".";
    }
    if (pos == 2 && path.size() >= 3 && path[1] == L':') {
        return path.substr(0, 3);
    }
    return path.substr(0, pos);
}

std::string ReadDebugString(HANDLE process, const OUTPUT_DEBUG_STRING_INFO& info) {
    if (!info.lpDebugStringData || info.nDebugStringLength == 0) {
        return {};
    }
    std::vector<char> buf(static_cast<size_t>(info.nDebugStringLength) + 2, '\0');
    SIZE_T bytesRead = 0;
    if (!ReadProcessMemory(process, info.lpDebugStringData, buf.data(),
                           info.nDebugStringLength, &bytesRead) ||
        bytesRead == 0) {
        return {};
    }

    if (info.fUnicode) {
        const size_t maxChars = bytesRead / sizeof(wchar_t);
        const auto* wide = reinterpret_cast<const wchar_t*>(buf.data());
        const size_t len = wcsnlen(wide, maxChars);
        return WideToUtf8(std::wstring(wide, len));
    }

    const size_t len = strnlen(buf.data(), bytesRead);
    return AcpToUtf8(buf.data(), len);
}

bool GetMappedDllPathW(HANDLE process, LPVOID baseAddress, std::wstring& outPath) {
    std::vector<wchar_t> buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetMappedFileNameW(
            process, baseAddress, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) {
            return false;
        }
        if (len < buffer.size() - 1) {
            outPath.assign(buffer.data(), len);
            return true;
        }
        if (buffer.size() >= 32768) {
            return false;
        }
        buffer.resize(buffer.size() * 2, L'\0');
    }
}

bool ParseStrictTimeoutMs(const std::wstring& raw, DWORD& outValue) {
    if (raw.empty()) {
        return false;
    }
    for (wchar_t ch : raw) {
        if (ch < L'0' || ch > L'9') {
            return false;
        }
    }
    errno = 0;
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(raw.c_str(), &end, 10);
    if (errno == ERANGE || !end || *end != L'\0' || parsed == 0 || parsed > 600000UL) {
        return false;
    }
    outValue = static_cast<DWORD>(parsed);
    return true;
}

bool ParseArgs(int argc, wchar_t** argv, Options& opts) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        auto needValue = [&](std::wstring& out) -> bool {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Missing value for %ls\n", arg.c_str());
                return false;
            }
            out = argv[++i];
            return true;
        };

        if (arg == L"--exe") {
            if (!needValue(opts.exePath)) return false;
        } else if (arg == L"--cwd") {
            if (!needValue(opts.cwd)) return false;
        } else if (arg == L"--args") {
            if (!needValue(opts.extraArgs)) return false;
        } else if (arg == L"--timeout-ms") {
            std::wstring raw;
            if (!needValue(raw)) return false;
            if (!ParseStrictTimeoutMs(raw, opts.timeoutMs)) {
                std::fprintf(stderr, "Invalid --timeout-ms value: %ls\n", raw.c_str());
                return false;
            }
        } else if (arg == L"--require-xaudio2") {
            opts.requireXAudio2 = true;
        } else if (arg == L"--allow-no-mempe") {
            opts.allowNoMempe = true;
        } else if (arg == L"--allow-dsound") {
            opts.forbidDsound = false;
        } else if (arg == L"--print-modules") {
            opts.printModules = true;
        } else if (arg == L"--help" || arg == L"-h") {
            std::puts("Usage: smoke_probe.exe --exe <path> [--cwd <dir>] [--args <str>] "
                      "[--timeout-ms <ms>] [--require-xaudio2] [--allow-no-mempe] "
                      "[--allow-dsound] [--print-modules]");
            std::exit(0);
        } else {
            std::fprintf(stderr, "Unknown option: %ls\n", arg.c_str());
            return false;
        }
    }

    if (opts.exePath.empty()) {
        std::fprintf(stderr, "Missing required --exe <path>\n");
        return false;
    }
    if (opts.cwd.empty()) {
        opts.cwd = ParentDirectory(opts.exePath);
    }
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options opts;
    if (!ParseArgs(argc, argv, opts)) {
        return 2;
    }

    std::wstring cmdLine = L"\"" + opts.exePath + L"\"";
    if (!opts.extraArgs.empty()) {
        cmdLine += L" ";
        cmdLine += opts.extraArgs;
    }
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    // Attach a kill-on-close Job Object so child teardown stays reliable even
    // if the probe terminates unexpectedly.
    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    if (job.value) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
                                     &limits, sizeof(limits))) {
            std::fprintf(stderr, "Warning: SetInformationJobObject failed (err=%lu)\n",
                         GetLastError());
        }
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(opts.exePath.c_str(), cmdBuf.data(), nullptr, nullptr,
                        FALSE, DEBUG_ONLY_THIS_PROCESS | CREATE_NEW_PROCESS_GROUP,
                        nullptr, opts.cwd.c_str(), &si, &pi)) {
        std::fprintf(stderr, "CreateProcessW failed (err=%lu): %ls\n",
                     GetLastError(), opts.exePath.c_str());
        return 2;
    }
    UniqueHandle processHandle(pi.hProcess);
    UniqueHandle threadHandle(pi.hThread);
    if (job.value && !AssignProcessToJobObject(job.value, pi.hProcess)) {
        std::fprintf(stderr, "Warning: AssignProcessToJobObject failed (err=%lu)\n",
                     GetLastError());
    }

    const ULONGLONG startTick = GetTickCount64();
    std::map<std::string, int> mempeCounts;
    std::map<std::string, std::string> displayNames;
    bool hasDsound = false;
    bool hasXAudio2 = false;
    int firstChanceFaults = 0;
    int unhandledFaults = 0;
    bool waitFailed = false;
    bool exited = false;
    DWORD exitCode = 0;

    while (GetTickCount64() - startTick < opts.timeoutMs) {
        DEBUG_EVENT ev{};
        if (!WaitForDebugEvent(&ev, 100)) {
            const DWORD err = GetLastError();
            if (err == ERROR_SEM_TIMEOUT) {
                continue;
            }
            std::fprintf(stderr, "WaitForDebugEvent failed (err=%lu)\n", err);
            waitFailed = true;
            break;
        }
        DWORD continueStatus = DBG_CONTINUE;

        switch (ev.dwDebugEventCode) {
        case OUTPUT_DEBUG_STRING_EVENT: {
            std::string line = ReadDebugString(pi.hProcess, ev.u.DebugString);
            TrimTrailingNewlines(line);
            const std::string marker = "[MemoryPE] Loaded module '";
            const size_t start = line.find(marker);
            if (start != std::string::npos) {
                const size_t nameBegin = start + marker.size();
                // Match "' at " per MemoryPE.cpp:373 so names containing apostrophes parse accurately.
                const size_t nameEnd = line.find("' at ", nameBegin);
                if (nameEnd != std::string::npos && nameEnd > nameBegin) {
                    const std::string rawName = line.substr(nameBegin, nameEnd - nameBegin);
                    const std::string key = ToLowerAscii(BaseNameUtf8(rawName));
                    mempeCounts[key]++;
                    displayNames.emplace(key, rawName);
                    if (key.find("core") != std::string::npos ||
                        key.find("basic3d") != std::string::npos ||
                        key.find("sound") != std::string::npos ||
                        key.find("system") != std::string::npos ||
                        key.find("lightmapper") != std::string::npos) {
                        std::printf("%s\n", line.c_str());
                    }
                }
            }
            break;
        }
        case LOAD_DLL_DEBUG_EVENT: {
            if (ev.u.LoadDll.hFile) {
                CloseHandle(ev.u.LoadDll.hFile);
            }
            std::wstring mappedPath;
            if (GetMappedDllPathW(pi.hProcess, ev.u.LoadDll.lpBaseOfDll, mappedPath)) {
                const std::wstring baseLower = ToLowerWideAscii(BaseNameWide(mappedPath));
                if (baseLower == L"dsound.dll") {
                    hasDsound = true;
                    std::printf("FOUND_OS_DLL: %s\n", WideToUtf8(mappedPath).c_str());
                } else if (baseLower.rfind(L"xaudio2", 0) == 0 &&
                           EndsWithWide(baseLower, L".dll")) {
                    hasXAudio2 = true;
                    std::printf("FOUND_OS_DLL: %s\n", WideToUtf8(mappedPath).c_str());
                }
            }
            break;
        }
        case CREATE_PROCESS_DEBUG_EVENT: {
            if (ev.u.CreateProcessInfo.hFile) {
                CloseHandle(ev.u.CreateProcessInfo.hFile);
            }
            break;
        }
        case EXCEPTION_DEBUG_EVENT: {
            const DWORD code = ev.u.Exception.ExceptionRecord.ExceptionCode;
            const bool isBenignDebugEvent =
                code == EXCEPTION_BREAKPOINT ||
                code == 0x40010006UL ||  // DBG_PRINTEXCEPTION_C
                code == 0x4001000AUL;    // DBG_PRINTEXCEPTION_WIDE_C
            if (!isBenignDebugEvent) {
                if (!ev.u.Exception.dwFirstChance) {
                    ++unhandledFaults;
                    std::printf("UNHANDLED_EXCEPTION 0x%08lX at %p\n",
                                code,
                                ev.u.Exception.ExceptionRecord.ExceptionAddress);
                } else if (code == EXCEPTION_ACCESS_VIOLATION) {
                    ++firstChanceFaults;
                    std::printf("FAULT 0x%08lX at %p (firstChance=1)\n",
                                code,
                                ev.u.Exception.ExceptionRecord.ExceptionAddress);
                }
                continueStatus = DBG_EXCEPTION_NOT_HANDLED;
            }
            break;
        }
        case EXIT_PROCESS_DEBUG_EVENT: {
            exited = true;
            exitCode = ev.u.ExitProcess.dwExitCode;
            ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, continueStatus);
            goto done;
        }
        default:
            break;
        }

        ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, continueStatus);
    }

done:
    bool teardownFailed = false;
    if (!exited) {
        if (!TerminateProcess(pi.hProcess, 0)) {
            const DWORD err = GetLastError();
            DWORD stillRunning = STILL_ACTIVE;
            if (!GetExitCodeProcess(pi.hProcess, &stillRunning) || stillRunning == STILL_ACTIVE) {
                std::fprintf(stderr, "TerminateProcess failed (err=%lu)\n", err);
                teardownFailed = true;
            }
        }
    }
    if (!DebugActiveProcessStop(pi.dwProcessId) && !exited) {
        std::fprintf(stderr, "Warning: DebugActiveProcessStop failed (err=%lu)\n",
                     GetLastError());
    }
    const DWORD waitResult = WaitForSingleObject(pi.hProcess, 5000);
    if (waitResult != WAIT_OBJECT_0) {
        std::fprintf(stderr, "Child process did not exit cleanly (waitResult=%lu err=%lu)\n",
                     waitResult, GetLastError());
        teardownFailed = true;
    }

    if (opts.printModules) {
        std::puts("=== MEMPE MODULES ===");
        for (const auto& [key, count] : mempeCounts) {
            std::printf("  %s x%d\n", displayNames[key].c_str(), count);
        }
    }

    int dups = 0;
    std::puts("=== DUPLICATES ===");
    for (const auto& [key, count] : mempeCounts) {
        if (count > 1) {
            std::printf("  DUP: %s x%d\n", displayNames[key].c_str(), count);
            ++dups;
        }
    }

    std::printf(
        "MEMPE_UNIQUE=%zu DUPS=%d XAUDIO2=%d DSOUND=%d FAULTS=%d FIRST_CHANCE_FAULTS=%d EXITED=%d EXITCODE=%lu\n",
        mempeCounts.size(),
        dups,
        hasXAudio2 ? 1 : 0,
        hasDsound ? 1 : 0,
        unhandledFaults,
        firstChanceFaults,
        exited ? 1 : 0,
        exitCode);
    std::fflush(stdout);

    const bool failed =
        waitFailed ||
        teardownFailed ||
        dups > 0 ||
        (opts.forbidDsound && hasDsound) ||
        (opts.requireXAudio2 && !hasXAudio2) ||
        (!opts.allowNoMempe && mempeCounts.empty()) ||
        unhandledFaults > 0 ||
        (exited && exitCode != 0);
    return failed ? 1 : 0;
}
