// DbpPluginAbi.h — Stable C plugin ABI for DarkBASIC Professional (v1).
//
// Replaces the legacy C++-mangled export scheme (e.g. "?CopyFileA@@YAX_K0@Z")
// and the `.rc` string-table command declarations with three undecorated
// `extern "C"` exports per plugin plus a versioned read-only descriptor.
//
// Design rules:
//   - C-compatible (C11 + C++17), no Windows headers, fixed-width types only.
//   - String handles are ALWAYS 64-bit (DbpStringHandle): the legacy
//     DWORD(K)-vs-DWORD_PTR(_K) truncation class is impossible by construction.
//   - Every struct crossing the boundary starts with (structSize, abiVersion).
//   - Inline validators never abort: they return a reason string or nullptr.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------------------
// Version + export names (undecorated, stable across MSVC versions / arch).
// ---------------------------------------------------------------------------
#define DBP_PLUGIN_ABI_VERSION 1u
#define DBP_PLUGIN_ABI_MAGIC 0x44504250u /* 'DBPP' little-endian */

#define DBP_PLUGIN_EXPORT_DESCRIPTOR "Dbp_GetPluginDescriptor"
#define DBP_PLUGIN_EXPORT_INITIALIZE "Dbp_InitializePlugin"
#define DBP_PLUGIN_EXPORT_SHUTDOWN "Dbp_ShutdownPlugin"

// ---------------------------------------------------------------------------
// Value model. Mirrors the DBPro compact signature letters so the existing
// TurnStringIntoCommand mapping (L F S B Y W D O R H X) translates 1:1,
// but with explicit widths instead of DWORD/DWORD_PTR ambiguity.
// ---------------------------------------------------------------------------
typedef uint64_t DbpStringHandle; // opaque host-owned string handle, 0 = null
typedef uint64_t DbpArrayHandle;  // opaque 64-bit array handle ('H'), 0 = null
typedef uint64_t DbpAnyValue;     // raw 64-bit untyped slot ('X'), no truncation

typedef enum DbpType {
    kDbpVoid = 0,
    kDbpInt32 = 1,       // L
    kDbpUInt32 = 2,      // D (colour/flag DWORD)
    kDbpFloat32 = 3,     // F
    kDbpFloat64 = 4,     // O (double)
    kDbpString = 5,      // S (DbpStringHandle, always 64-bit)
    kDbpBool32 = 6,      // B
    kDbpInt16 = 7,       // W (word)
    kDbpInt8 = 8,        // Y (byte)
    kDbpInt64 = 9,       // R (64-bit int)
    kDbpArrayHandle = 10,// H (DbpArrayHandle, always 64-bit)
    kDbpAny = 11         // X (DbpAnyValue, raw 64-bit untyped slot)
} DbpType;

typedef enum DbpStatus {
    kDbpOk = 0,
    kDbpErrVersion = -1,
    kDbpErrInvalidArg = -2,
    kDbpErrHostRejected = -3
} DbpStatus;

typedef struct DbpValue {
    DbpType type;
    union {
        int32_t i32;
        uint32_t u32;
        float f32;
        double f64;
        DbpStringHandle str;
        int32_t b32;
        int16_t i16;
        int8_t i8;
        int64_t i64;
        DbpArrayHandle arr;
        DbpAnyValue any;
    } as;
} DbpValue;

// ---------------------------------------------------------------------------
// Host services: the ONLY struct crossing the boundary in v1. Narrow,
// versioned, validated. Replaces the raw mutable GlobStruct* handshake.
// ---------------------------------------------------------------------------
typedef struct DbpHostServices DbpHostServices;
typedef DbpStatus (*DbpCreateStringFn)(void* context, DbpStringHandle* outHandle, const char* utf8);
typedef DbpStatus (*DbpDeleteStringFn)(void* context, DbpStringHandle handle);
typedef void (*DbpReportErrorFn)(void* context, int32_t code, const char* message);

struct DbpHostServices {
    uint32_t structSize;   // sizeof(DbpHostServices) as seen by the host
    uint32_t abiVersion;   // DBP_PLUGIN_ABI_VERSION
    void* context;         // host-owned; passed back to every callback below
    DbpCreateStringFn createString;
    DbpDeleteStringFn deleteString;
    DbpReportErrorFn reportError;
};

// Per-call context passed to DbpInvokeFn.
// For commands with returnType == kDbpString and (flags & kDbpFlagByRefOut) == 0,
// the thunk captures the caller's hidden RCX (pOldDestStr) into oldDestStr
// and shifts user args (RDX/XMM1, R8/XMM2, R9/XMM3, [rsp+40]) into args[0..3].
// Wrappers forward (ctx ? ctx->oldDestStr : 0) as the callee's hidden first
// pDestStr/dwDestStr argument so previous strings are released properly.
// For all other calls (including kDbpFlagByRefOut string commands such as
// READ STRING), oldDestStr is 0 and user args start at RCX/XMM0.
typedef struct DbpCallContext {
    const DbpHostServices* host;
    DbpStringHandle oldDestStr;
} DbpCallContext;

typedef DbpStatus (*DbpInvokeFn)(const DbpCallContext* ctx,
                                 const DbpValue* args,
                                 DbpValue* ret);
typedef DbpStatus (*DbpLifecycleFn)(const DbpHostServices* host);

// ---------------------------------------------------------------------------
// Command + plugin descriptors: read-only constant data owned by the DLL.
// flags bit 0 (kDbpFlagByRefOut) preserves the legacy '*' contract: the
// result flows to a by-ref out variable and the backend encodes the return
// as (base + 10), except array-handle ('H') which stays 7, exactly like
// TurnStringIntoCommand did. starIndex holds the 1-based parameter index to
// the left of '*' (matching GetReturnParamPlace / dwStarPos), or 0 when
// kDbpFlagByRefOut is clear.
// ---------------------------------------------------------------------------
#define kDbpFlagByRefOut 1u
#define kDbpFlagAll 1u

typedef struct DbpCommandDesc {
    const char* keyword;   // e.g. "CLOSE FILE" (non-empty)
    const char* paramSig;  // compact letters, e.g. "LS" (may be "" or "0")
    DbpType returnType;
    const char* helpText;  // may be NULL
    DbpInvokeFn invoke;    // never NULL
    uint32_t flags;        // kDbpFlag* bits only
    uint32_t starIndex;    // 1-based '*' out-param index if kDbpFlagByRefOut, else 0
} DbpCommandDesc;

typedef struct DbpPluginDescriptor {
    uint32_t magic;              // DBP_PLUGIN_ABI_MAGIC
    uint32_t abiVersion;         // DBP_PLUGIN_ABI_VERSION
    const char* pluginName;      // e.g. "DBProFile" (non-empty)
    uint32_t pluginVersion;
    uint32_t commandCount;       // > 0
    const DbpCommandDesc* commands;
    DbpLifecycleFn onLoad;       // may be nullptr (replaces Constructor)
    DbpLifecycleFn onUnload;     // may be nullptr (replaces Destructor)
} DbpPluginDescriptor;

// Entry points implemented BY each plugin (declared here for documentation;
// resolved by the host via GetProcAddress on the plain names above).
//   const DbpPluginDescriptor* Dbp_GetPluginDescriptor(void);
//   DbpStatus Dbp_InitializePlugin(const DbpHostServices* host);
//   void Dbp_ShutdownPlugin(void);

#ifdef __cplusplus
} // extern "C"
#endif

#ifdef __cplusplus
static_assert(sizeof(DbpValue) == 16, "DbpValue ABI layout must be 16 bytes");
static_assert(sizeof(DbpCallContext) == 16, "DbpCallContext ABI layout must be 16 bytes");
#else
_Static_assert(sizeof(DbpValue) == 16, "DbpValue ABI layout must be 16 bytes");
_Static_assert(sizeof(DbpCallContext) == 16, "DbpCallContext ABI layout must be 16 bytes");
#endif

// ---------------------------------------------------------------------------
// Inline validators (internal linkage, safe in both C and C++ translation
// units). Return nullptr when valid, else a static reason string.
// ---------------------------------------------------------------------------
#ifdef __cplusplus
inline size_t Dbp_ParamSigLength(const char* sig) {
#else
static inline size_t Dbp_ParamSigLength(const char* sig) {
#endif
    size_t len = 0;
    if (sig == NULL || sig[0] == '\0' || (sig[0] == '0' && sig[1] == '\0'))
        return 0;
    while (sig[len] != '\0') ++len;
    return len;
}

#ifdef __cplusplus
inline const char* Dbp_ValidateDescriptor(const DbpPluginDescriptor* d) {
#else
static inline const char* Dbp_ValidateDescriptor(const DbpPluginDescriptor* d) {
#endif
    if (d == NULL) return "null descriptor";
    if (d->magic != DBP_PLUGIN_ABI_MAGIC) return "bad magic";
    if (d->abiVersion != DBP_PLUGIN_ABI_VERSION) return "ABI version mismatch";
    if (d->pluginName == NULL || d->pluginName[0] == '\0') return "empty plugin name";
    if (d->commands == NULL) return "null command table";
    if (d->commandCount == 0) return "empty command table";
    for (uint32_t i = 0; i < d->commandCount; ++i) {
        const DbpCommandDesc* c = &d->commands[i];
        if (c->keyword == NULL || c->keyword[0] == '\0') return "empty keyword";
        if (c->invoke == NULL) return "null invoke";
        if (c->returnType < kDbpVoid || c->returnType > kDbpAny) return "invalid return type";
        if ((c->flags & (uint32_t)~kDbpFlagAll) != 0) return "unknown command flags";
        if ((c->flags & kDbpFlagByRefOut) != 0) {
            const size_t paramLen = Dbp_ParamSigLength(c->paramSig);
            if (c->starIndex == 0 || c->starIndex > paramLen)
                return "invalid starIndex for by-ref command";
        } else if (c->starIndex != 0) {
            return "non-zero starIndex without kDbpFlagByRefOut";
        }
    }
    return NULL;
}

#ifdef __cplusplus
inline const char* Dbp_ValidateHostServices(const DbpHostServices* h) {
#else
static inline const char* Dbp_ValidateHostServices(const DbpHostServices* h) {
#endif
    if (h == NULL) return "null host services";
    if (h->structSize < (uint32_t)offsetof(DbpHostServices, reportError) + (uint32_t)sizeof(void*))
        return "undersized host services";
    if (h->abiVersion != DBP_PLUGIN_ABI_VERSION) return "ABI version mismatch";
    return NULL;
}
