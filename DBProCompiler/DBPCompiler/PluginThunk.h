// PluginThunk.h — x64 call thunks bridging legacy native call sites to
// DbpInvokeFn (DbpPluginAbi.h v1).
//
// A thunk is position-dependent machine code emitted for one explicit
// DbpThunkSignature: it receives legacy native arguments (Windows x64
// calling convention), marshals them into a DbpValue array, invokes
// DbpInvokeFn(ctx, args, ret), and converts the return value back to the
// legacy shape. The emitter is pure (bytes in, bytes out); executable
// allocation is the caller's job (see RwxBlock).
#pragma once

#include "DbpPluginAbi.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dbp {
namespace plugin {

// Explicit binary shape of one thunk: positional user parameter classes
// (max 4: RCX/RDX/R8/R9 or XMM0-XMM3; or for non-by-ref kDbpString returns,
// hidden RCX = pOldDestStr followed by up to 4 user args in RDX/XMM1, R8/XMM2,
// R9/XMM3, and [rsp_entry+40]).
struct DbpThunkSignature {
    std::vector<DbpType> params;
    DbpType returnType = kDbpVoid;
    bool byRefOut = false;
};

struct DbpThunkCall {
    const DbpCallContext* ctx = nullptr;
    DbpInvokeFn invoke = nullptr;
};

enum class ThunkError {
    None,
    TooManyParams,
    NullInvoke,
    NullContext,
    VoidParam
};

struct ThunkResult {
    ThunkError error = ThunkError::None;
    std::vector<uint8_t> code; // entry point at offset 0
    std::string detail;
    bool ok() const noexcept { return error == ThunkError::None; }
};

constexpr size_t kDbpThunkMaxParams = 4;

// Builds an emitter signature from descriptor user-syntax letters
// (L F S B Y W D O R H X; "" and "0" mean no params). Unknown letters and
// arities above the envelope fail closed — the caller surfaces the detail
// instead of guessing.
struct ThunkSignatureResult {
    bool ok = false;
    DbpThunkSignature signature;
    std::string detail;
};

ThunkSignatureResult BuildThunkSignature(const char* paramSig,
                                         DbpType returnType,
                                         uint32_t flags = 0);

// Emits thunk machine code (Windows x64). Fails closed: any unsupported
// shape yields an error, never best-effort bytes.
ThunkResult EmitCallThunk(const DbpThunkSignature& signature,
                          const DbpThunkCall& call);

// RAII executable allocation: RW while writing, RX once sealed (W^X).
// Process-lifetime ownership; move-only.
class RwxBlock {
public:
    static RwxBlock Allocate(size_t bytes, std::string& error);
    RwxBlock() = default;
    RwxBlock(RwxBlock&& other) noexcept;
    RwxBlock& operator=(RwxBlock&& other) noexcept;
    RwxBlock(const RwxBlock&) = delete;
    RwxBlock& operator=(const RwxBlock&) = delete;
    ~RwxBlock();

    bool valid() const noexcept { return base_ != nullptr; }
    void* code() const noexcept { return base_; }
    size_t size() const noexcept { return size_; }
    bool Seal(std::string& error);

private:
    void* base_ = nullptr;
    size_t size_ = 0;
};

// Pooled W^X executable arena: allocates 64 KB chunks (matching Windows
// VirtualAlloc allocation granularity) and packs 16-byte-aligned thunks into
// them instead of reserving 64 KB per thunk. Single-threaded load-phase
// ownership; move-only.
class ThunkArena {
public:
    static constexpr size_t kDefaultChunkBytes = 64 * 1024;

    explicit ThunkArena(size_t chunkBytes = kDefaultChunkBytes) noexcept;
    ThunkArena(ThunkArena&& other) noexcept;
    ThunkArena& operator=(ThunkArena&& other) noexcept;
    ThunkArena(const ThunkArena&) = delete;
    ThunkArena& operator=(const ThunkArena&) = delete;
    ~ThunkArena();

    // Copies emitted thunk bytes into a 16-byte-aligned slot, flushes the
    // instruction cache, and seals the chunk PAGE_EXECUTE_READ.
    void* Emit(const std::vector<uint8_t>& code, std::string& error);
    void Clear() noexcept;

    size_t ChunkCount() const noexcept { return chunks_.size(); }
    size_t ThunkCount() const noexcept { return thunkCount_; }
    size_t BytesUsed() const noexcept { return bytesUsed_; }

private:
    struct Chunk {
        void* base = nullptr;
        size_t capacity = 0;
        size_t used = 0;
        bool sealed = false;
    };

    size_t chunkBytes_ = kDefaultChunkBytes;
    std::vector<Chunk> chunks_;
    size_t thunkCount_ = 0;
    size_t bytesUsed_ = 0;
};

} // namespace plugin
} // namespace dbp
