// PluginManager.cpp — implementation of the v1 plugin registry.
#include "PluginManager.h"
#include "PluginThunk.h"

#include <cctype>
#include <cstring>
#include <string_view>

namespace dbp {
namespace plugin {

namespace {

PluginLoadError MakeError(PluginLoadErrorCode code,
                          const std::string& dllName,
                          const char* reason) {
    PluginLoadError error;
    error.code = code;
    error.dllName = dllName;
    error.detail = reason != nullptr ? reason : "invalid plugin";
    return error;
}

} // namespace

std::string PluginManager::NormalizeKeyword(const std::string& keyword) {
    std::string normalized;
    normalized.reserve(keyword.size());
    for (unsigned char ch : keyword) {
        normalized.push_back(static_cast<char>(std::toupper(ch)));
    }
    return normalized;
}

std::string PluginManager::NormalizeSignature(const char* sig) {
    if (sig == nullptr || sig[0] == '\0' || (sig[0] == '0' && sig[1] == '\0')) {
        return "";
    }
    std::string normalized;
    for (const char* p = sig; *p != '\0'; ++p) {
        normalized.push_back(
            static_cast<char>(std::toupper(static_cast<unsigned char>(*p))));
    }
    return normalized;
}

bool PluginManager::SameSignature(const char* left, const std::string& right) {
    return NormalizeSignature(left) == NormalizeSignature(right.c_str());
}

char DbpTypeToTokenChar(DbpType type) {
    switch (type) {
        case kDbpVoid: return 'V';
        case kDbpInt32: return 'L';
        case kDbpUInt32: return 'D';
        case kDbpFloat32: return 'F';
        case kDbpFloat64: return 'O';
        case kDbpString: return 'S';
        case kDbpBool32: return 'B';
        case kDbpInt16: return 'W';
        case kDbpInt8: return 'Y';
        case kDbpInt64: return 'R';
        case kDbpArrayHandle: return 'H';
        case kDbpAny: return 'X';
        default: return '?';
    }
}

bool TokenCharToDbpType(char ch, DbpType& out) {
    switch (static_cast<char>(std::toupper(static_cast<unsigned char>(ch)))) {
        case 'V': out = kDbpVoid; return true;
        case 'L': out = kDbpInt32; return true;
        case 'D': out = kDbpUInt32; return true;
        case 'F': out = kDbpFloat32; return true;
        case 'O': out = kDbpFloat64; return true;
        case 'S': out = kDbpString; return true;
        case 'B': out = kDbpBool32; return true;
        case 'W': out = kDbpInt16; return true;
        case 'Y': out = kDbpInt8; return true;
        case 'R': out = kDbpInt64; return true;
        case 'H': out = kDbpArrayHandle; return true;
        case 'X': out = kDbpAny; return true;
        default: return false;
    }
}

std::string FormatCallToken(const std::string& pluginName,
                            const std::string& keyword,
                            const std::string& paramSig,
                            DbpType returnType) {
    const std::string normalizedSig =
        (paramSig == "0") ? std::string() : paramSig;
    std::string upperSig;
    upperSig.reserve(normalizedSig.size());
    for (unsigned char ch : normalizedSig) {
        upperSig.push_back(static_cast<char>(std::toupper(ch)));
    }
    std::string token;
    token.reserve(std::strlen(kDbpCallTokenScheme) + pluginName.size() +
                  keyword.size() + upperSig.size() + 5);
    token += kDbpCallTokenScheme;
    token.push_back(':');
    token += pluginName;
    token.push_back(':');
    token += keyword;
    token.push_back(':');
    token += upperSig;
    token.push_back(':');
    token.push_back(DbpTypeToTokenChar(returnType));
    return token;
}

bool ParseCallToken(const std::string& token,
                    std::string& pluginName,
                    std::string& keyword,
                    std::string& paramSig,
                    DbpType& returnType) {
    constexpr std::string_view scheme(kDbpCallTokenScheme);
    constexpr std::string_view colon(":");
    const std::string_view view(token);
    if (view.size() <= scheme.size() + colon.size() ||
        view.substr(0, scheme.size()) != scheme ||
        view.substr(scheme.size(), colon.size()) != colon) {
        return false;
    }
    const size_t prefixSize = scheme.size() + colon.size();
    const size_t pluginSep = view.find(':', prefixSize);
    if (pluginSep == std::string_view::npos) {
        return false;
    }
    const size_t retSep = view.rfind(':');
    if (retSep == std::string_view::npos || retSep <= pluginSep) {
        return false;
    }
    const size_t sigSep = view.rfind(':', retSep - 1);
    if (sigSep == std::string_view::npos || sigSep <= pluginSep) {
        return false;
    }
    const std::string_view plugin = view.substr(prefixSize, pluginSep - prefixSize);
    const std::string_view word = view.substr(pluginSep + 1, sigSep - pluginSep - 1);
    const std::string_view sig = view.substr(sigSep + 1, retSep - sigSep - 1);
    const std::string_view ret = view.substr(retSep + 1);
    if (plugin.empty() || word.empty() || ret.size() != 1) {
        return false;
    }
    DbpType parsedRet = kDbpVoid;
    if (!TokenCharToDbpType(ret[0], parsedRet)) {
        return false;
    }
    pluginName.assign(plugin.data(), plugin.size());
    keyword.assign(word.data(), word.size());
    paramSig.assign(sig.data(), sig.size());
    if (paramSig == "0") {
        paramSig.clear();
    }
    returnType = parsedRet;
    return true;
}

uint32_t DbpTypeToLegacyReturnParam(DbpType type) {
    switch (type) {
        case kDbpInt32: return 1;
        case kDbpFloat32: return 2;
        case kDbpString: return 3;
        case kDbpBool32: return 4;
        case kDbpInt8: return 5;
        case kDbpInt16: return 6;
        case kDbpUInt32:
        case kDbpArrayHandle: return 7;
        case kDbpFloat64: return 8;
        case kDbpInt64: return 9;
        case kDbpAny: return 501;
        case kDbpVoid:
        default: return 0;
    }
}

bool IsThunkCompatible(const DbpCommandDesc& cmd) {
    if (cmd.keyword == nullptr || cmd.keyword[0] == '\0') {
        return false;
    }
    if (cmd.invoke == nullptr) {
        return false;
    }
    if ((cmd.flags & kDbpFlagByRefOut) != 0) {
        return false;
    }
    if (cmd.returnType < kDbpVoid || cmd.returnType > kDbpAny) {
        return false;
    }
    if (cmd.paramSig == nullptr || cmd.paramSig[0] == '\0') {
        return true;
    }
    size_t count = 0;
    for (const char* p = cmd.paramSig; *p != '\0'; ++p) {
        if (*p == '0' && p[1] == '\0' && count == 0) {
            return true; // legacy "no params" marker
        }
        switch (*p) {
            case 'L': case 'F': case 'S': case 'B': case 'Y':
            case 'W': case 'D': case 'O': case 'R': case 'H': case 'X':
                break;
            default:
                return false;
        }
        if (++count > kDbpThunkMaxParams) {
            return false;
        }
    }
    return true;
}

AddressResult ResolveCommandAddress(const PluginManager& manager,
                                    const std::string& stored,
                                    LegacyLookupFn legacyLookup,
                                    ThunkRequestFn thunkRequest) {
    AddressResult result;
    std::string pluginName;
    std::string keyword;
    std::string paramSig;
    DbpType returnType = kDbpVoid;
    if (!ParseCallToken(stored, pluginName, keyword, paramSig, returnType)) {
        // Fail closed for malformed DBP1: tokens so they never reach GetProcAddress.
        if (stored.rfind(std::string(kDbpCallTokenScheme) + ":", 0) == 0) {
            result.detail = "Malformed v1 call token '" + stored + "'";
            return result;
        }
        const uintptr_t address =
            legacyLookup ? legacyLookup(stored) : 0;
        if (address != 0) {
            result.kind = AddressKind::Legacy;
            result.address = address;
            return result;
        }
        result.detail = "Could not find function '" + stored + "'";
        return result;
    }
    const DbpCommandDesc* cmd = manager.ResolveCallToken(stored);
    if (cmd == nullptr) {
        result.detail = "Unknown v1 command '" + stored + "'";
        return result;
    }
    if (!IsThunkCompatible(*cmd)) {
        result.detail = "Command '" + stored +
            "' is not thunk-compatible (by-ref/out-of-range shape)";
        return result;
    }
    std::string thunkDetail;
    const uintptr_t thunk =
        thunkRequest ? thunkRequest(*cmd, thunkDetail) : 0;
    if (thunk == 0) {
        result.detail = "Could not build thunk for '" + stored + "'";
        if (!thunkDetail.empty()) {
            result.detail += ": " + thunkDetail;
        }
        return result;
    }
    result.kind = AddressKind::Thunk;
    result.address = thunk;
    return result;
}

PluginLoadResult PluginManager::RegisterDescriptor(
    const std::string& dllName,
    const DbpPluginDescriptor* descriptor,
    DuplicateKeywordPolicy policy,
    PluginLifecycleExports lifecycle) {
    if (descriptor != nullptr &&
        descriptor->abiVersion != DBP_PLUGIN_ABI_VERSION) {
        return PluginLoadResult::Failure(MakeError(
            PluginLoadErrorCode::AbiVersionMismatch, dllName,
            "ABI version mismatch"));
    }
    if (const char* reason = Dbp_ValidateDescriptor(descriptor); reason != nullptr) {
        return PluginLoadResult::Failure(MakeError(
            PluginLoadErrorCode::InvalidDescriptor, dllName, reason));
    }
    for (uint32_t i = 0; i < descriptor->commandCount; ++i) {
        const DbpCommandDesc& cmd = descriptor->commands[i];
        const std::string key = NormalizeKeyword(cmd.keyword);
        const auto existing = commands_.find(key);
        if (existing != commands_.end()) {
            for (const RegisteredCommand& entry : existing->second) {
                if (entry.ownerPlugin != descriptor->pluginName &&
                    entry.command != nullptr &&
                    entry.command->returnType == cmd.returnType &&
                    SameSignature(entry.command->paramSig,
                                  cmd.paramSig != nullptr ? cmd.paramSig : "")) {
                    if (policy == DuplicateKeywordPolicy::Reject) {
                        PluginLoadError error;
                        error.code = PluginLoadErrorCode::DuplicateKeyword;
                        error.dllName = dllName;
                        error.detail =
                            "keyword '" + std::string(cmd.keyword) +
                            "' already registered by '" + entry.ownerPlugin + "'";
                        return PluginLoadResult::Failure(std::move(error));
                    }
                }
            }
        }
    }
    for (uint32_t i = 0; i < descriptor->commandCount; ++i) {
        const DbpCommandDesc& cmd = descriptor->commands[i];
        const std::string key = NormalizeKeyword(cmd.keyword);
        const char* sig = cmd.paramSig != nullptr ? cmd.paramSig : "";
        bool skip = false;
        if (policy == DuplicateKeywordPolicy::Ignore) {
            const auto existing = commands_.find(key);
            if (existing != commands_.end()) {
                for (const RegisteredCommand& entry : existing->second) {
                    if (entry.ownerPlugin != descriptor->pluginName &&
                        entry.command != nullptr &&
                        entry.command->returnType == cmd.returnType &&
                        SameSignature(entry.command->paramSig, sig)) {
                        skip = true;
                        break;
                    }
                }
            }
        }
        if (!skip) {
            commands_[key].push_back(
                RegisteredCommand{&cmd, descriptor->pluginName});
        }
    }
    plugins_.push_back(RegisteredPlugin{dllName, descriptor, lifecycle, false, false});
    return PluginLoadResult::Success();
}

PluginLoadResult PluginManager::InitializeAll(const DbpHostServices* host) {
    if (const char* reason = Dbp_ValidateHostServices(host); reason != nullptr) {
        return PluginLoadResult::Failure(MakeError(
            PluginLoadErrorCode::InvalidDescriptor, "", reason));
    }
    for (RegisteredPlugin& plugin : plugins_) {
        if (plugin.initialized) {
            continue;
        }
        if (plugin.lifecycle.initialize != nullptr) {
            const DbpStatus status = plugin.lifecycle.initialize(host);
            if (status != kDbpOk) {
                const std::string failedDll = plugin.dllName;
                const std::string detail =
                    "Dbp_InitializePlugin failed with status " +
                    std::to_string(static_cast<int>(status));
                ShutdownAll(host);
                PluginLoadError error;
                error.code = PluginLoadErrorCode::InvalidDescriptor;
                error.dllName = failedDll;
                error.detail = detail;
                return PluginLoadResult::Failure(std::move(error));
            }
        }
        plugin.initialized = true;
    }
    return PluginLoadResult::Success();
}

PluginLoadResult PluginManager::LoadAll(const DbpHostServices* host) {
    if (const char* reason = Dbp_ValidateHostServices(host); reason != nullptr) {
        return PluginLoadResult::Failure(MakeError(
            PluginLoadErrorCode::InvalidDescriptor, "", reason));
    }
    for (RegisteredPlugin& plugin : plugins_) {
        if (plugin.loaded || plugin.descriptor == nullptr) {
            continue;
        }
        if (plugin.descriptor->onLoad != nullptr) {
            const DbpStatus status = plugin.descriptor->onLoad(host);
            if (status != kDbpOk) {
                const std::string failedDll = plugin.dllName;
                const std::string detail =
                    "descriptor onLoad failed with status " +
                    std::to_string(static_cast<int>(status));
                ShutdownAll(host);
                PluginLoadError error;
                error.code = PluginLoadErrorCode::InvalidDescriptor;
                error.dllName = failedDll;
                error.detail = detail;
                return PluginLoadResult::Failure(std::move(error));
            }
        }
        plugin.loaded = true;
    }
    return PluginLoadResult::Success();
}

void PluginManager::ShutdownAll(const DbpHostServices* host) {
    for (auto it = plugins_.rbegin(); it != plugins_.rend(); ++it) {
        if (it->loaded && it->descriptor != nullptr &&
            it->descriptor->onUnload != nullptr) {
            it->descriptor->onUnload(host);
        }
        it->loaded = false;
    }
    for (auto it = plugins_.rbegin(); it != plugins_.rend(); ++it) {
        if (it->initialized && it->lifecycle.shutdown != nullptr) {
            it->lifecycle.shutdown();
        }
        it->initialized = false;
    }
}

const DbpCommandDesc* PluginManager::ResolveCommand(
    const std::string& keyword) const {
    const auto found = commands_.find(NormalizeKeyword(keyword));
    if (found == commands_.end() || found->second.empty()) {
        return nullptr;
    }
    return found->second.front().command;
}

const DbpCommandDesc* PluginManager::ResolveCommandExact(
    const std::string& keyword, const std::string& paramSig) const {
    const auto found = commands_.find(NormalizeKeyword(keyword));
    if (found == commands_.end()) {
        return nullptr;
    }
    for (const RegisteredCommand& entry : found->second) {
        if (entry.command != nullptr && SameSignature(entry.command->paramSig, paramSig)) {
            return entry.command;
        }
    }
    return nullptr;
}

const DbpCommandDesc* PluginManager::ResolveCommandExact(
    const std::string& keyword,
    const std::string& paramSig,
    DbpType returnType) const {
    const auto found = commands_.find(NormalizeKeyword(keyword));
    if (found == commands_.end()) {
        return nullptr;
    }
    for (const RegisteredCommand& entry : found->second) {
        if (entry.command != nullptr &&
            entry.command->returnType == returnType &&
            SameSignature(entry.command->paramSig, paramSig)) {
            return entry.command;
        }
    }
    return nullptr;
}

const DbpCommandDesc* PluginManager::ResolveCallToken(
    const std::string& token) const {
    std::string pluginName;
    std::string keyword;
    std::string paramSig;
    DbpType returnType = kDbpVoid;
    if (!ParseCallToken(token, pluginName, keyword, paramSig, returnType)) {
        return nullptr;
    }
    const std::string wanted = NormalizeKeyword(keyword);
    for (const RegisteredPlugin& plugin : plugins_) {
        if (plugin.descriptor == nullptr ||
            plugin.descriptor->pluginName == nullptr ||
            pluginName != plugin.descriptor->pluginName) {
            continue;
        }
        for (uint32_t i = 0; i < plugin.descriptor->commandCount; ++i) {
            const DbpCommandDesc& cmd = plugin.descriptor->commands[i];
            if (cmd.keyword != nullptr &&
                NormalizeKeyword(cmd.keyword) == wanted &&
                cmd.returnType == returnType &&
                SameSignature(cmd.paramSig, paramSig)) {
                return &cmd;
            }
        }
        return nullptr;
    }
    return nullptr;
}

PluginLoadResult PluginManager::NegotiateHostServices(
    const std::string& dllName, const DbpHostServices* host) const {
    if (host != nullptr && host->abiVersion != DBP_PLUGIN_ABI_VERSION) {
        return PluginLoadResult::Failure(MakeError(
            PluginLoadErrorCode::AbiVersionMismatch, dllName,
            "ABI version mismatch"));
    }
    if (const char* reason = Dbp_ValidateHostServices(host); reason != nullptr) {
        return PluginLoadResult::Failure(MakeError(
            PluginLoadErrorCode::InvalidDescriptor, dllName, reason));
    }
    return PluginLoadResult::Success();
}

void PluginManager::Clear() {
    plugins_.clear();
    commands_.clear();
}

} // namespace plugin
} // namespace dbp
