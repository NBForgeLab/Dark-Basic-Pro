// PluginThunk.cpp — Windows x64 thunk emitter + pooled executable allocator.
//
// Frame contract (Windows x64, entry rsp%16==8):
//   sub rsp, FRAME           // FRAME%16==8 restores 16B alignment for CALL
//   [rsp+0  .. +32)          // shadow space for invoke
//   [rsp+32 .. +32+16*n)     // DbpValue args array (16B each)
//   [rsp+retOff .. +16)      // DbpValue ret slot, zeroed
//   [rsp+ctxOff .. +16)      // per-call DbpCallContext {host, oldDestStr}
//
// Return ABI (matches TaskEmitter.cpp:568-586):
//   kDbpFloat32 -> 32-bit IEEE-754 float bit pattern in EAX (NOT XMM0)
//   kDbpFloat64 -> 64-bit double in XMM0
//   kDbpInt64/kDbpString/kDbpArrayHandle/kDbpAny -> full 64-bit RAX
//   other scalar types -> 32-bit EAX (zero-extended into RAX)
//
// Hidden pOldDestStr ABI (matches ParseInstruction.cpp:354-362):
//   When returnType == kDbpString && !byRefOut, incoming RCX is pOldDestStr
//   (captured into localCtx.oldDestStr) and user args shift to RDX/XMM1,
//   R8/XMM2, R9/XMM3, and the 5th ABI stack slot [rsp_entry + 40].
//
// Marshal order is load-bearing: incoming RCX and user arg registers are
// read BEFORE rcx/rdx/r8 are repurposed for the invoke call.
#include "PluginThunk.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace dbp {
namespace plugin {

namespace {

// DbpValue layout: {int32 type; byte pad[4]; union{...} 8 bytes} = 16.
constexpr uint32_t kValueSize = 16;
constexpr uint32_t kContextSize = 16;
constexpr uint32_t kShadowSpace = 32;
constexpr uint32_t kEntryStackArg5Offset = 40; // return addr (8) + shadow (32)
constexpr size_t kThunkAlignment = 16;

size_t AlignUp(size_t value, size_t alignment) noexcept {
    return (value + alignment - 1) & ~(alignment - 1);
}

enum class ThunkSlotClass { Signed32, Unsigned32, Word64, Float32, Float64 };

bool ClassifyThunkParam(DbpType type, ThunkSlotClass& slot) {
    switch (type) {
        case kDbpInt32: slot = ThunkSlotClass::Signed32; return true;
        case kDbpUInt32:
        case kDbpBool32:
        case kDbpInt8:
        case kDbpInt16: slot = ThunkSlotClass::Unsigned32; return true;
        case kDbpInt64:
        case kDbpString:
        case kDbpArrayHandle:
        case kDbpAny: slot = ThunkSlotClass::Word64; return true;
        case kDbpFloat32: slot = ThunkSlotClass::Float32; return true;
        case kDbpFloat64: slot = ThunkSlotClass::Float64; return true;
        case kDbpVoid:
        default: return false;
    }
}

struct ThunkEmitter {
    std::vector<uint8_t> out;
    void u8(uint8_t b) { out.push_back(b); }
    void u32(uint32_t v) {
        out.push_back(static_cast<uint8_t>(v));
        out.push_back(static_cast<uint8_t>(v >> 8));
        out.push_back(static_cast<uint8_t>(v >> 16));
        out.push_back(static_cast<uint8_t>(v >> 24));
    }
    void u64(uint64_t v) {
        u32(static_cast<uint32_t>(v));
        u32(static_cast<uint32_t>(v >> 32));
    }
    // Emits ModRM + SIB(rsp) + disp8/disp32; modrmBase = (reg << 3) | 4.
    void dispRsp(uint8_t modrmBase, uint32_t disp) {
        if (disp <= 127u) {
            u8(static_cast<uint8_t>(modrmBase | 0x40u));
            u8(0x24);
            u8(static_cast<uint8_t>(disp));
        } else {
            u8(static_cast<uint8_t>(modrmBase | 0x80u));
            u8(0x24);
            u32(disp);
        }
    }
    void subRsp(uint32_t bytes) {
        if (bytes <= 127u) {
            u8(0x48); u8(0x83); u8(0xEC); u8(static_cast<uint8_t>(bytes));
        } else {
            u8(0x48); u8(0x81); u8(0xEC); u32(bytes);
        }
    }
    void addRsp(uint32_t bytes) {
        if (bytes <= 127u) {
            u8(0x48); u8(0x83); u8(0xC4); u8(static_cast<uint8_t>(bytes));
        } else {
            u8(0x48); u8(0x81); u8(0xC4); u32(bytes);
        }
    }
    // movabs r64, imm64 — only rax(0) is used.
    void movAbs(uint8_t reg, uint64_t imm) {
        u8(0x48);
        u8(static_cast<uint8_t>(0xB8 + reg));
        u64(imm);
    }
};

} // namespace

ThunkSignatureResult BuildThunkSignature(const char* paramSig,
                                         DbpType returnType,
                                         uint32_t flags) {
    ThunkSignatureResult result;
    if (returnType < kDbpVoid || returnType > kDbpAny) {
        result.detail = "unsupported return type for thunk bridging";
        return result;
    }
    DbpThunkSignature signature;
    signature.returnType = returnType;
    signature.byRefOut = (flags & kDbpFlagByRefOut) != 0;
    if (paramSig != nullptr && paramSig[0] != '\0' &&
        !(paramSig[0] == '0' && paramSig[1] == '\0')) {
        for (const char* p = paramSig; *p != '\0'; ++p) {
            DbpType type = kDbpVoid;
            switch (*p) {
                case 'L': type = kDbpInt32; break;
                case 'F': type = kDbpFloat32; break;
                case 'S': type = kDbpString; break;
                case 'B': type = kDbpBool32; break;
                case 'Y': type = kDbpInt8; break;
                case 'W': type = kDbpInt16; break;
                case 'D': type = kDbpUInt32; break;
                case 'O': type = kDbpFloat64; break;
                case 'R': type = kDbpInt64; break;
                case 'H': type = kDbpArrayHandle; break;
                case 'X': type = kDbpAny; break;
                default: {
                    result.detail =
                        std::string("unsupported parameter letter '") + *p +
                        "' for thunk bridging";
                    return result;
                }
            }
            signature.params.push_back(type);
        }
    }
    if (signature.params.size() > kDbpThunkMaxParams) {
        result.detail = "thunk supports at most 4 positional parameters";
        return result;
    }
    result.ok = true;
    result.signature = std::move(signature);
    return result;
}

ThunkResult EmitCallThunk(const DbpThunkSignature& signature,
                          const DbpThunkCall& call) {
    ThunkResult result;
    const size_t n = signature.params.size();
    if (n > kDbpThunkMaxParams) {
        result.error = ThunkError::TooManyParams;
        result.detail = "thunk supports at most 4 positional parameters";
        return result;
    }
    if (call.invoke == nullptr) {
        result.error = ThunkError::NullInvoke;
        result.detail = "thunk requires a non-null invoke pointer";
        return result;
    }
    if (call.ctx == nullptr) {
        result.error = ThunkError::NullContext;
        result.detail = "thunk requires a non-null call context";
        return result;
    }
    if (signature.returnType < kDbpVoid || signature.returnType > kDbpAny) {
        result.error = ThunkError::VoidParam;
        result.detail = "unsupported return type for thunk";
        return result;
    }
    std::vector<ThunkSlotClass> slots;
    slots.reserve(n);
    for (DbpType param : signature.params) {
        ThunkSlotClass slot = ThunkSlotClass::Signed32;
        if (!ClassifyThunkParam(param, slot)) {
            result.error = ThunkError::VoidParam;
            result.detail = "void is not a valid thunk parameter type";
            return result;
        }
        slots.push_back(slot);
    }

    const bool hasHiddenDestStr =
        (signature.returnType == kDbpString && !signature.byRefOut);
    const uint32_t argsOff = kShadowSpace;
    const uint32_t retOff = argsOff + kValueSize * static_cast<uint32_t>(n);
    const uint32_t ctxOff = retOff + kValueSize;
    uint32_t frame = ctxOff + kContextSize;
    if (frame % 16u == 0u) {
        frame += 8u;
    }

    ThunkEmitter e;
    e.subRsp(frame);

    // Populate per-call DbpCallContext on the stack FIRST so incoming RCX
    // (hidden pOldDestStr for non-by-ref string returns) is preserved and
    // nested calls cannot clobber shared host context state.
    if (hasHiddenDestStr) {
        // mov [rsp + ctxOff + 8], rcx
        e.u8(0x48); e.u8(0x89); e.dispRsp(0x0C, ctxOff + 8u);
    } else {
        // mov qword ptr [rsp + ctxOff + 8], 0
        e.u8(0x48); e.u8(0xC7); e.dispRsp(0x04, ctxOff + 8u); e.u32(0);
    }
    // Load call.ctx->host dynamically via scratch RAX (not an arg register).
    e.movAbs(0, reinterpret_cast<uint64_t>(call.ctx));
    e.u8(0x48); e.u8(0x8B); e.u8(0x00); // mov rax, [rax]
    e.u8(0x48); e.u8(0x89); e.dispRsp(0x04, ctxOff); // mov [rsp + ctxOff], rax

    // Marshal incoming user arguments into DbpValue slots (before clobbering).
    for (size_t i = 0; i < n; ++i) {
        const uint32_t abiSlot = static_cast<uint32_t>(i + (hasHiddenDestStr ? 1 : 0));
        const uint32_t d = argsOff + kValueSize * static_cast<uint32_t>(i);
        const uint32_t v = d + 8u;
        // mov dword ptr [rsp + d], typeTag
        e.u8(0xC7); e.dispRsp(0x04, d);
        e.u32(static_cast<uint32_t>(signature.params[i]));

        if (abiSlot == 4u) {
            // 5th Windows x64 ABI argument lives on the caller's stack.
            const uint32_t src = frame + kEntryStackArg5Offset;
            switch (slots[i]) {
                case ThunkSlotClass::Signed32:
                    // movsxd rax, dword ptr [rsp + src]; mov [rsp + v], rax
                    e.u8(0x48); e.u8(0x63); e.dispRsp(0x04, src);
                    e.u8(0x48); e.u8(0x89); e.dispRsp(0x04, v);
                    break;
                case ThunkSlotClass::Unsigned32:
                case ThunkSlotClass::Float32:
                    // mov eax, dword ptr [rsp + src] (zero-extends); mov [rsp + v], rax
                    e.u8(0x8B); e.dispRsp(0x04, src);
                    e.u8(0x48); e.u8(0x89); e.dispRsp(0x04, v);
                    break;
                case ThunkSlotClass::Word64:
                case ThunkSlotClass::Float64:
                    // mov rax, qword ptr [rsp + src]; mov [rsp + v], rax
                    e.u8(0x48); e.u8(0x8B); e.dispRsp(0x04, src);
                    e.u8(0x48); e.u8(0x89); e.dispRsp(0x04, v);
                    break;
            }
            continue;
        }

        switch (slots[i]) {
            case ThunkSlotClass::Signed32:
                // movsxd rax, r32[abiSlot]; mov [rsp + v], rax
                if (abiSlot < 2u) {
                    e.u8(0x48); e.u8(0x63);
                    e.u8(static_cast<uint8_t>(0xC1 + abiSlot)); // C1=ecx C2=edx
                } else {
                    e.u8(0x49); e.u8(0x63);
                    e.u8(static_cast<uint8_t>(0xC0 + (abiSlot - 2u))); // C0=r8d C1=r9d
                }
                e.u8(0x48); e.u8(0x89); e.dispRsp(0x04, v);
                break;
            case ThunkSlotClass::Unsigned32:
                // mov eax, r32[abiSlot] (zero-extends); mov [rsp + v], rax
                if (abiSlot < 2u) {
                    e.u8(0x8B);
                    e.u8(static_cast<uint8_t>(0xC1 + abiSlot));
                } else {
                    e.u8(0x41); e.u8(0x8B);
                    e.u8(static_cast<uint8_t>(0xC0 + (abiSlot - 2u)));
                }
                e.u8(0x48); e.u8(0x89); e.dispRsp(0x04, v);
                break;
            case ThunkSlotClass::Word64: {
                // mov [rsp + v], r64[abiSlot]
                static const uint8_t kRegBase[4] = {0x0C, 0x14, 0x04, 0x0C}; // rcx, rdx, r8, r9
                e.u8(abiSlot < 2u ? 0x48 : 0x4C);
                e.u8(0x89);
                e.dispRsp(kRegBase[abiSlot], v);
                break;
            }
            case ThunkSlotClass::Float32:
                // Zero upper 32 bits so DbpValue::as has deterministic bits.
                e.u8(0xC7); e.dispRsp(0x04, v + 4u); e.u32(0);
                // movss [rsp + v], xmm[abiSlot]
                e.u8(0xF3); e.u8(0x0F); e.u8(0x11);
                e.dispRsp(static_cast<uint8_t>((abiSlot << 3) | 0x04u), v);
                break;
            case ThunkSlotClass::Float64:
                // movsd [rsp + v], xmm[abiSlot]
                e.u8(0xF2); e.u8(0x0F); e.u8(0x11);
                e.dispRsp(static_cast<uint8_t>((abiSlot << 3) | 0x04u), v);
                break;
        }
    }

    // Zero the ret slot.
    e.u8(0x48); e.u8(0xC7); e.dispRsp(0x04, retOff); e.u32(0);
    e.u8(0x48); e.u8(0xC7); e.dispRsp(0x04, retOff + 8u); e.u32(0);

    // Invoke: rcx=&localCtx, rdx=&args[0], r8=&ret.
    e.u8(0x48); e.u8(0x8D); e.dispRsp(0x0C, ctxOff);
    e.u8(0x48); e.u8(0x8D); e.dispRsp(0x14, argsOff);
    e.u8(0x4C); e.u8(0x8D); e.dispRsp(0x04, retOff);
    e.movAbs(0, reinterpret_cast<uint64_t>(call.invoke));
    e.u8(0xFF); e.u8(0xD0); // call rax

    // Convert return value to the DBPro x64 backend register contract.
    switch (signature.returnType) {
        case kDbpVoid:
            break;
        case kDbpFloat64:
            // movsd xmm0, [rsp + retOff + 8] (TaskEmitter MOVMEMXMM0)
            e.u8(0xF2); e.u8(0x0F); e.u8(0x10);
            e.dispRsp(0x04, retOff + 8u);
            break;
        case kDbpInt64:
        case kDbpString:
        case kDbpArrayHandle:
        case kDbpAny:
            // mov rax, [rsp + retOff + 8] (full 64-bit RAX)
            e.u8(0x48); e.u8(0x8B);
            e.dispRsp(0x04, retOff + 8u);
            break;
        case kDbpFloat32:
            // mov eax, [rsp + retOff + 8] (TaskEmitter MOVMEMRAX4 reads EAX!)
        default:
            // 32-bit scalar/float32 bit pattern -> EAX (zero-extended to RAX)
            e.u8(0x8B);
            e.dispRsp(0x04, retOff + 8u);
            break;
    }

    e.addRsp(frame);
    e.u8(0xC3); // ret

    result.code = std::move(e.out);
    return result;
}

RwxBlock RwxBlock::Allocate(size_t bytes, std::string& error) {
    RwxBlock block;
    if (bytes == 0) {
        error = "cannot allocate an empty executable block";
        return block;
    }
    void* mem = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE,
                             PAGE_READWRITE);
    if (mem == nullptr) {
        error = "VirtualAlloc failed";
        return block;
    }
    block.base_ = mem;
    block.size_ = bytes;
    return block;
}

RwxBlock::RwxBlock(RwxBlock&& other) noexcept
    : base_(other.base_), size_(other.size_) {
    other.base_ = nullptr;
    other.size_ = 0;
}

RwxBlock& RwxBlock::operator=(RwxBlock&& other) noexcept {
    if (this != &other) {
        if (base_ != nullptr) {
            VirtualFree(base_, 0, MEM_RELEASE);
        }
        base_ = other.base_;
        size_ = other.size_;
        other.base_ = nullptr;
        other.size_ = 0;
    }
    return *this;
}

RwxBlock::~RwxBlock() {
    if (base_ != nullptr) {
        VirtualFree(base_, 0, MEM_RELEASE);
    }
}

bool RwxBlock::Seal(std::string& error) {
    if (base_ == nullptr) {
        error = "cannot seal an empty block";
        return false;
    }
    DWORD previous = 0;
    if (VirtualProtect(base_, size_, PAGE_EXECUTE_READ, &previous) == 0) {
        error = "VirtualProtect failed";
        return false;
    }
    return true;
}

ThunkArena::ThunkArena(size_t chunkBytes) noexcept
    : chunkBytes_(chunkBytes == 0 ? kDefaultChunkBytes : chunkBytes) {}

ThunkArena::ThunkArena(ThunkArena&& other) noexcept
    : chunkBytes_(other.chunkBytes_),
      chunks_(std::move(other.chunks_)),
      thunkCount_(other.thunkCount_),
      bytesUsed_(other.bytesUsed_) {
    other.thunkCount_ = 0;
    other.bytesUsed_ = 0;
}

ThunkArena& ThunkArena::operator=(ThunkArena&& other) noexcept {
    if (this != &other) {
        Clear();
        chunkBytes_ = other.chunkBytes_;
        chunks_ = std::move(other.chunks_);
        thunkCount_ = other.thunkCount_;
        bytesUsed_ = other.bytesUsed_;
        other.thunkCount_ = 0;
        other.bytesUsed_ = 0;
    }
    return *this;
}

ThunkArena::~ThunkArena() {
    Clear();
}

void ThunkArena::Clear() noexcept {
    for (Chunk& chunk : chunks_) {
        if (chunk.base != nullptr) {
            VirtualFree(chunk.base, 0, MEM_RELEASE);
        }
    }
    chunks_.clear();
    thunkCount_ = 0;
    bytesUsed_ = 0;
}

void* ThunkArena::Emit(const std::vector<uint8_t>& code, std::string& error) {
    if (code.empty()) {
        error = "cannot emit an empty thunk";
        return nullptr;
    }
    Chunk* target = nullptr;
    size_t writeOffset = 0;
    if (!chunks_.empty()) {
        Chunk& tail = chunks_.back();
        const size_t aligned = AlignUp(tail.used, kThunkAlignment);
        if (aligned <= tail.capacity && code.size() <= tail.capacity - aligned) {
            target = &tail;
            writeOffset = aligned;
        }
    }
    if (target == nullptr) {
        const size_t pageSize = 4096;
        const size_t needed = AlignUp(code.size(), pageSize);
        const size_t capacity = (std::max)(chunkBytes_, needed);
        void* mem = VirtualAlloc(nullptr, capacity, MEM_COMMIT | MEM_RESERVE,
                                 PAGE_READWRITE);
        if (mem == nullptr) {
            error = "VirtualAlloc failed for thunk arena chunk";
            return nullptr;
        }
        chunks_.push_back(Chunk{mem, capacity, 0, false});
        target = &chunks_.back();
        writeOffset = 0;
    }

    DWORD previous = 0;
    if (target->sealed) {
        if (VirtualProtect(target->base, target->capacity, PAGE_READWRITE,
                           &previous) == 0) {
            error = "VirtualProtect(RW) failed for thunk arena chunk";
            return nullptr;
        }
        target->sealed = false;
    }

    uint8_t* dst = static_cast<uint8_t*>(target->base) + writeOffset;
    std::memcpy(dst, code.data(), code.size());
    FlushInstructionCache(GetCurrentProcess(), dst, code.size());

    if (VirtualProtect(target->base, target->capacity, PAGE_EXECUTE_READ,
                       &previous) == 0) {
        error = "VirtualProtect(RX) failed for thunk arena chunk";
        return nullptr;
    }
    target->sealed = true;
    target->used = writeOffset + code.size();
    ++thunkCount_;
    bytesUsed_ += code.size();
    return dst;
}

} // namespace plugin
} // namespace dbp
