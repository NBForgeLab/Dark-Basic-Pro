// PluginManager.h — RAII registry for DBPro v1 C-ABI plugins.
//
// Owns the keyword index built from DbpPluginDescriptor tables. The
// descriptors themselves remain owned by their DLLs (non-owning pointers),
// exactly like string literals: the manager never frees them.
//
// Unit-tested paths take injected descriptor pointers and never touch disk;
// OS loading (LoadLibrary) is isolated in LoadFromDirectory (follow-up) so
// tests run anywhere without real DLLs.
#pragma once

#include "DbpPluginAbi.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dbp {
namespace plugin {

enum class PluginLoadErrorCode {
    InvalidDescriptor,
    AbiVersionMismatch,
    DuplicateKeyword
};

enum class DuplicateKeywordPolicy {
    Reject,
    Ignore
};

struct PluginLoadError {
    PluginLoadErrorCode code = PluginLoadErrorCode::InvalidDescriptor;
    std::string dllName;
    std::string detail;
};

class PluginLoadResult {
public:
    static PluginLoadResult Success() { return PluginLoadResult(); }
    static PluginLoadResult Failure(PluginLoadError error) {
        PluginLoadResult result;
        result.error_ = std::move(error);
        return result;
    }
    bool has_value() const noexcept { return !error_.has_value(); }
    explicit operator bool() const noexcept { return has_value(); }
    const PluginLoadError& error() const { return error_.value(); }

private:
    PluginLoadResult() = default;
    std::optional<PluginLoadError> error_;
};

// Canonical call token stored in compiled command tables for v1 plugins:
// "DBP1:<pluginName>:<keyword>:<paramSig>:<retLetter>".
// Encoding paramSig + returnType makes overloaded keywords (e.g. STR$,
// CALL DLL void vs int, OPEN FILE BLOCK, LOAD SOUND) unambiguous.
// A mangled export name or legacy 3-part token never satisfies ParseCallToken.
constexpr const char* kDbpCallTokenScheme = "DBP1";

char DbpTypeToTokenChar(DbpType type);
bool TokenCharToDbpType(char ch, DbpType& out);

std::string FormatCallToken(const std::string& pluginName,
                            const std::string& keyword,
                            const std::string& paramSig,
                            DbpType returnType);
bool ParseCallToken(const std::string& token,
                    std::string& pluginName,
                    std::string& keyword,
                    std::string& paramSig,
                    DbpType& returnType);

// Maps a v1 DbpType to the legacy dwReturnParam code consumed by
// CInstructionTable::AddCommandCore2 (0=void,1=L,2=F,3=S,4=B,5=Y,6=W,
// 7=D/H,8=O,9=R,501=X — the cFirstParamChar switch in TurnStringIntoCommand).
uint32_t DbpTypeToLegacyReturnParam(DbpType type);

// Thunk-safety gate for the EXE reference patcher: true when a command's
// user-syntax shape can be bridged by the thunk emitter (positional scalar,
// string, array-handle 'H', or any-type 'X' args, at most 4 user params, no
// by-ref out contract). Non-by-ref kDbpString returns support up to 4 user
// params plus the hidden RCX pOldDestStr (5 Windows x64 ABI slots).
bool IsThunkCompatible(const DbpCommandDesc& cmd);

// Discriminated result of reference resolution (see EXEBlock.cpp).
enum class AddressKind { Legacy, Thunk, Error };

struct AddressResult {
    AddressKind kind = AddressKind::Error;
    std::uintptr_t address = 0;
    std::string detail;
};

class PluginManager;

using LegacyLookupFn = std::function<std::uintptr_t(const std::string&)>;
using ThunkRequestFn =
    std::function<std::uintptr_t(const DbpCommandDesc&, std::string& detail)>;

// Resolves one stored command-table string to a callable address:
// non-tokens go through the legacy lookup untouched; v1 tokens resolve
// through the manager and request a thunk. Never falls back across worlds:
// a token never reaches GetProcAddress, a legacy name never reaches invoke.
AddressResult ResolveCommandAddress(const PluginManager& manager,
                                    const std::string& stored,
                                    LegacyLookupFn legacyLookup,
                                    ThunkRequestFn thunkRequest);

using DbpInitializeExportFn = DbpStatus (*)(const DbpHostServices*);
using DbpShutdownExportFn = void (*)();

struct PluginLifecycleExports {
    DbpInitializeExportFn initialize = nullptr;
    DbpShutdownExportFn shutdown = nullptr;
};

struct RegisteredPlugin {
    std::string dllName;
    const DbpPluginDescriptor* descriptor = nullptr;
    PluginLifecycleExports lifecycle{};
    bool initialized = false;
    bool loaded = false;
};

struct RegisteredCommand {
    const DbpCommandDesc* command = nullptr;
    std::string ownerPlugin;
};

class PluginManager {
public:
    PluginManager() = default;
    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    // Validates and indexes a plugin descriptor. The descriptor must outlive
    // the manager. Returns Success, or a typed Failure carrying DLL + reason.
    PluginLoadResult RegisterDescriptor(
        const std::string& dllName,
        const DbpPluginDescriptor* descriptor,
        DuplicateKeywordPolicy policy = DuplicateKeywordPolicy::Reject,
        PluginLifecycleExports lifecycle = {});

    // Lifecycle orchestration (spec §5.4):
    //   1. InitializeAll(host) calls Dbp_InitializePlugin(host) in order.
    //   2. LoadAll(host) calls descriptor->onLoad(host) in order (post-InitDisplay).
    //   3. ShutdownAll(host) calls onUnload(host) then Dbp_ShutdownPlugin() in reverse.
    PluginLoadResult InitializeAll(const DbpHostServices* host);
    PluginLoadResult LoadAll(const DbpHostServices* host);
    void ShutdownAll(const DbpHostServices* host);

    // Case-insensitive keyword lookup. Returns the first overload when a
    // keyword repeats (transitional; exact overloads via ResolveCommandExact).
    // Returns nullptr when unknown.
    const DbpCommandDesc* ResolveCommand(const std::string& keyword) const;

    // Exact overload lookup by (keyword, parameter-signature), both matched
    // case-insensitively. Returns nullptr when no overload matches.
    const DbpCommandDesc* ResolveCommandExact(const std::string& keyword,
                                              const std::string& paramSig) const;

    // Exact overload lookup including return type (disambiguates statement vs
    // expression forms such as CALL DLL void vs int).
    const DbpCommandDesc* ResolveCommandExact(const std::string& keyword,
                                              const std::string& paramSig,
                                              DbpType returnType) const;

    // Resolves a canonical "DBP1:<plugin>:<keyword>:<paramSig>:<retLetter>"
    // token to its exact command overload. Returns nullptr for malformed or
    // legacy 3-part tokens, unknown plugins, and legacy mangled names.
    const DbpCommandDesc* ResolveCallToken(const std::string& token) const;

    // Validates a host-services handshake offer in the context of one DLL.
    PluginLoadResult NegotiateHostServices(const std::string& dllName,
                                           const DbpHostServices* host) const;

    size_t PluginCount() const noexcept { return plugins_.size(); }
    void Clear();

private:
    static std::string NormalizeKeyword(const std::string& keyword);
    static std::string NormalizeSignature(const char* sig);
    static bool SameSignature(const char* left, const std::string& right);

    std::vector<RegisteredPlugin> plugins_;
    std::unordered_map<std::string, std::vector<RegisteredCommand>> commands_;
};

} // namespace plugin
} // namespace dbp
