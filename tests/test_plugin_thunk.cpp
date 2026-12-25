#include <gtest/gtest.h>

#include <windows.h>

#include <bit>
#include <cstdint>
#include <cstring>

#include "PluginThunk.h"

// x64 call thunks bridging legacy native call sites to DbpInvokeFn.
// Includes raw register-level caller stubs so C++ calling-convention rules
// cannot mask EAX vs XMM0 returns or the hidden RCX pOldDestStr contract.

namespace {

struct CapturedArg {
    DbpType type = kDbpVoid;
    uint64_t bits = 0;
};

struct Capture {
    CapturedArg args[4]{};
    uint32_t count = 0;
    const DbpHostServices* hostSeen = nullptr;
    DbpStringHandle oldDestStrSeen = 0;
    DbpValue ret{};
    bool called = false;
};

Capture* g_capture = nullptr;
DbpStatus g_stubStatus = kDbpOk;

DbpStatus CaptureInvoke(const DbpCallContext* ctx, const DbpValue* args, DbpValue* ret) {
    if (g_capture == nullptr) {
        return kDbpErrInvalidArg;
    }
    g_capture->called = true;
    g_capture->hostSeen = ctx != nullptr ? ctx->host : nullptr;
    g_capture->oldDestStrSeen = ctx != nullptr ? ctx->oldDestStr : 0;
    for (uint32_t i = 0; i < g_capture->count; ++i) {
        g_capture->args[i].type = args[i].type;
        uint64_t bits = 0;
        std::memcpy(&bits, &args[i].as, sizeof(bits));
        g_capture->args[i].bits = bits;
    }
    if (ret != nullptr) {
        *ret = g_capture->ret;
    }
    return g_stubStatus;
}

DbpCallContext TestContext() {
    DbpCallContext ctx{};
    ctx.host = nullptr;
    ctx.oldDestStr = 0;
    return ctx;
}

void* EmitToArena(dbp::plugin::ThunkArena& arena, const std::vector<uint8_t>& code) {
    std::string err;
    void* mem = arena.Emit(code, err);
    EXPECT_NE(mem, nullptr) << err;
    return mem;
}

// Emits a raw x64 probe calling a 0-arg thunk (R8) with poisoned EAX=0 and
// XMM0=0x7FC01234, recording the raw EAX and XMM0 bit patterns returned.
struct FloatProbeResult {
    uint32_t eax = 0;
    uint32_t xmm0 = 0;
};

FloatProbeResult CallThunkInspectEaxAndXmm0(dbp::plugin::ThunkArena& arena, void* thunk) {
    // void probe(uint32_t* outEax [rcx], uint32_t* outXmm0 [rdx], void* thunk [r8])
    static const uint8_t kProbe[] = {
        0x53,                               // push rbx
        0x56,                               // push rsi
        0x48, 0x83, 0xEC, 0x28,             // sub rsp, 40 (16B aligned)
        0x48, 0x89, 0xCB,                   // mov rbx, rcx
        0x48, 0x89, 0xD6,                   // mov rsi, rdx
        0xB8, 0x34, 0x12, 0xC0, 0x7F,       // mov eax, 0x7FC01234
        0x66, 0x0F, 0x6E, 0xC0,             // movd xmm0, eax
        0x31, 0xC0,                         // xor eax, eax
        0x41, 0xFF, 0xD0,                   // call r8
        0x89, 0x03,                         // mov [rbx], eax
        0x66, 0x0F, 0x7E, 0x06,             // movd [rsi], xmm0
        0x48, 0x83, 0xC4, 0x28,             // add rsp, 40
        0x5E,                               // pop rsi
        0x5B,                               // pop rbx
        0xC3                                // ret
    };
    const std::vector<uint8_t> bytes(kProbe, kProbe + sizeof(kProbe));
    void* mem = EmitToArena(arena, bytes);
    FloatProbeResult out{};
    if (mem != nullptr) {
        using ProbeFn = void (*)(uint32_t*, uint32_t*, void*);
        reinterpret_cast<ProbeFn>(mem)(&out.eax, &out.xmm0, thunk);
    }
    return out;
}

// Raw caller for a 4-user-arg non-by-ref kDbpString thunk:
//   RCX = oldDestStr, RDX = strArg0, XMM2 = floatArg1, R9 = anyArg2, [rsp+32] = arg3Bits (64-bit).
struct StringCallArgs {
    uint64_t oldDestStr = 0;
    uint64_t arg0 = 0;
    float arg1 = 0.0f;
    uint64_t arg2 = 0;
    uint64_t arg3Bits = 0;
};

uint64_t CallStringThunkWithHiddenRcx(dbp::plugin::ThunkArena& arena,
                                      void* thunk,
                                      const StringCallArgs& a) {
    // uint64_t probe(const StringCallArgs* [rcx], void* thunk [rdx])
    static const uint8_t kProbe[] = {
        0x48, 0x83, 0xEC, 0x38,             // sub rsp, 56 (entry%16==8 -> rsp%16==0; 5th arg at [rsp+32])
        0x49, 0x89, 0xD2,                   // mov r10, rdx (thunk)
        0x49, 0x89, 0xCB,                   // mov r11, rcx (args ptr)
        0x4D, 0x8B, 0x43, 0x20,             // mov rax, [r11 + 32] (arg3Bits) -> wait: use rax!
    };
    (void)kProbe;
    // Build with exact bytes (RAX carries arg3Bits to [rsp+32]).
    const std::vector<uint8_t> code = {
        0x48, 0x83, 0xEC, 0x38,             // sub rsp, 56
        0x49, 0x89, 0xD2,                   // mov r10, rdx             (r10 = thunk)
        0x49, 0x89, 0xCB,                   // mov r11, rcx             (r11 = &a)
        0x49, 0x8B, 0x43, 0x20,             // mov rax, [r11 + 0x20]    (arg3Bits)
        0x48, 0x89, 0x44, 0x24, 0x20,       // mov [rsp + 0x20], rax    (5th ABI slot = [rsp_entry + 40])
        0x49, 0x8B, 0x0B,                   // mov rcx, [r11 + 0x00]    (hidden pOldDestStr)
        0x49, 0x8B, 0x53, 0x08,             // mov rdx, [r11 + 0x08]    (user arg 0)
        0xF3, 0x41, 0x0F, 0x10, 0x53, 0x10, // movss xmm2, [r11 + 0x10] (user arg 1)
        0x4D, 0x8B, 0x4B, 0x18,             // mov r9,  [r11 + 0x18]    (user arg 2)
        0x41, 0xFF, 0xD2,                   // call r10
        0x48, 0x83, 0xC4, 0x38,             // add rsp, 56
        0xC3                                // ret
    };
    void* mem = EmitToArena(arena, code);
    if (mem == nullptr) {
        return 0;
    }
    using ProbeFn = uint64_t (*)(const StringCallArgs*, void*);
    return reinterpret_cast<ProbeFn>(mem)(&a, thunk);
}

} // namespace

TEST(PluginThunkTest, EmitsVoidIntCommandAndMarshalsArg) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpInt32};
    sig.returnType = kDbpVoid;
    DbpCallContext ctx = TestContext();

    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &CaptureInvoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;
    ASSERT_FALSE(result.code.empty());

    Capture cap;
    cap.count = 1;
    g_capture = &cap;
    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);
    using Fn = void (*)(int32_t);
    reinterpret_cast<Fn>(mem)(42);
    g_capture = nullptr;

    ASSERT_TRUE(cap.called);
    EXPECT_EQ(cap.args[0].type, kDbpInt32);
    EXPECT_EQ(static_cast<int32_t>(cap.args[0].bits), 42);
}

TEST(PluginThunkTest, ReturnsInt32Sum) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpInt32, kDbpInt32};
    sig.returnType = kDbpInt32;

    struct Summer {
        static DbpStatus Invoke(const DbpCallContext*, const DbpValue* args, DbpValue* ret) {
            ret->type = kDbpInt32;
            ret->as.i32 = args[0].as.i32 + args[1].as.i32;
            return kDbpOk;
        }
    };
    DbpCallContext ctx = TestContext();
    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &Summer::Invoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);
    using Fn = int32_t (*)(int32_t, int32_t);
    EXPECT_EQ(reinterpret_cast<Fn>(mem)(40, 2), 42);
}

TEST(PluginThunkTest, PassesStringHandleWithoutTruncation) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpString};
    sig.returnType = kDbpVoid;
    DbpCallContext ctx = TestContext();

    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &CaptureInvoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    Capture cap;
    cap.count = 1;
    g_capture = &cap;
    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);
    using Fn = void (*)(uint64_t);
    reinterpret_cast<Fn>(mem)(0x123456789ABCDEF0ULL);
    g_capture = nullptr;

    ASSERT_TRUE(cap.called);
    EXPECT_EQ(cap.args[0].type, kDbpString);
    EXPECT_EQ(cap.args[0].bits, 0x123456789ABCDEF0ULL);
}

TEST(PluginThunkTest, Float32ReturnsBitPatternInEaxNotXmm0) {
    // Regression for TaskEmitter.cpp:568-586 (MOVMEMRAX4 reads EAX for float32,
    // NOT XMM0). Raw probe poisons XMM0 and EAX before invoking the thunk.
    dbp::plugin::DbpThunkSignature sig;
    sig.returnType = kDbpFloat32;

    struct ConstFloat {
        static DbpStatus Invoke(const DbpCallContext*, const DbpValue*, DbpValue* ret) {
            // Write raw IEEE-754 bits for 42.5f (0x422A0000) as an integer
            // immediate so invoke itself does not touch volatile XMM0 under /Od.
            ret->type = kDbpFloat32;
            ret->as.u32 = 0x422A0000u;
            return kDbpOk;
        }
    };
    DbpCallContext ctx = TestContext();
    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &ConstFloat::Invoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);

    const FloatProbeResult probe = CallThunkInspectEaxAndXmm0(arena, mem);
    EXPECT_EQ(probe.eax, std::bit_cast<uint32_t>(42.5f));
    EXPECT_EQ(probe.xmm0, 0x7FC01234u);
}

TEST(PluginThunkTest, MarshalsMixedIntFloatDoubleAndReturnsFloatBitsInEax) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpInt32, kDbpFloat32, kDbpFloat64, kDbpString};
    sig.returnType = kDbpFloat32;

    struct Mixer {
        static DbpStatus Invoke(const DbpCallContext*, const DbpValue* args, DbpValue* ret) {
            if (args[0].as.i32 != 7) return kDbpErrInvalidArg;
            if (args[1].as.f32 != 1.5f) return kDbpErrInvalidArg;
            if (args[2].as.f64 != 2.5) return kDbpErrInvalidArg;
            if (args[3].as.str != 0x0FEDULL) return kDbpErrInvalidArg;
            ret->type = kDbpFloat32;
            ret->as.f32 = 4.25f;
            return kDbpOk;
        }
    };
    DbpCallContext ctx = TestContext();
    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &Mixer::Invoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);
    // DBPro backend reads float32 return bits from EAX (uint32_t ABI return).
    using Fn = uint32_t (*)(int32_t, float, double, uint64_t);
    const uint32_t gotBits = reinterpret_cast<Fn>(mem)(7, 1.5f, 2.5, 0x0FEDULL);
    EXPECT_EQ(gotBits, std::bit_cast<uint32_t>(4.25f));
}

TEST(PluginThunkTest, StringReturnCapturesHiddenRcxAndShiftsFourUserArgs) {
    // Regression for ParseInstruction.cpp:354-362: hidden RCX = pOldDestStr,
    // user args shifted to RDX/XMM1, R8/XMM2, R9/XMM3, and [rsp_entry + 40].
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpString, kDbpFloat32, kDbpAny, kDbpFloat64};
    sig.returnType = kDbpString;

    DbpHostServices fakeHost{};
    fakeHost.structSize = sizeof(DbpHostServices);
    fakeHost.abiVersion = DBP_PLUGIN_ABI_VERSION;
    DbpCallContext ctx{&fakeHost, 0};

    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &CaptureInvoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    Capture cap;
    cap.count = 4;
    cap.ret.type = kDbpString;
    cap.ret.as.str = 0x0000CAFEBABE0042ULL;
    g_capture = &cap;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);

    StringCallArgs callArgs;
    callArgs.oldDestStr = 0x0000ABCD12345678ULL;
    callArgs.arg0 = 0x0000111122223333ULL;
    callArgs.arg1 = 1.5f;
    callArgs.arg2 = 0xFEDCBA9876543210ULL;
    callArgs.arg3Bits = std::bit_cast<uint64_t>(3.25);

    const uint64_t got = CallStringThunkWithHiddenRcx(arena, mem, callArgs);
    g_capture = nullptr;

    ASSERT_TRUE(cap.called);
    EXPECT_EQ(cap.hostSeen, &fakeHost);
    EXPECT_EQ(cap.oldDestStrSeen, 0x0000ABCD12345678ULL);
    EXPECT_EQ(cap.args[0].type, kDbpString);
    EXPECT_EQ(cap.args[0].bits, 0x0000111122223333ULL);
    EXPECT_EQ(cap.args[1].type, kDbpFloat32);
    EXPECT_EQ(cap.args[1].bits, static_cast<uint64_t>(std::bit_cast<uint32_t>(1.5f)));
    EXPECT_EQ(cap.args[2].type, kDbpAny);
    EXPECT_EQ(cap.args[2].bits, 0xFEDCBA9876543210ULL);
    EXPECT_EQ(cap.args[3].type, kDbpFloat64);
    EXPECT_EQ(cap.args[3].bits, std::bit_cast<uint64_t>(3.25));
    EXPECT_EQ(got, 0x0000CAFEBABE0042ULL);
}

TEST(PluginThunkTest, StringReturnWithInt32InFifthAbiSlotSignExtends) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpString, kDbpInt32, kDbpArrayHandle, kDbpInt32};
    sig.returnType = kDbpString;
    DbpCallContext ctx = TestContext();

    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &CaptureInvoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    Capture cap;
    cap.count = 4;
    cap.ret.type = kDbpString;
    cap.ret.as.str = 0x55AAULL;
    g_capture = &cap;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);

    using Fn = uint64_t (*)(uint64_t, uint64_t, int32_t, uint64_t, int32_t);
    const uint64_t got = reinterpret_cast<Fn>(mem)(
        0x9988776655443322ULL, 0x1122334455667788ULL, 7, 0x8877665544332211ULL, -12345);
    g_capture = nullptr;

    ASSERT_TRUE(cap.called);
    EXPECT_EQ(cap.oldDestStrSeen, 0x9988776655443322ULL);
    EXPECT_EQ(cap.args[0].bits, 0x1122334455667788ULL);
    EXPECT_EQ(static_cast<int32_t>(cap.args[1].bits), 7);
    EXPECT_EQ(cap.args[2].type, kDbpArrayHandle);
    EXPECT_EQ(cap.args[2].bits, 0x8877665544332211ULL);
    EXPECT_EQ(static_cast<int64_t>(cap.args[3].bits), -12345);
    EXPECT_EQ(got, 0x55AAULL);
}

TEST(PluginThunkTest, StringReturnByRefDoesNotShiftHiddenRcx) {
    // READ STRING (kDbpFlagByRefOut): GetReturnParam()==13, NOT 3, so caller
    // passes user args starting at RCX/RDX with no hidden pOldDestStr.
    auto built = dbp::plugin::BuildThunkSignature("LS", kDbpString, kDbpFlagByRefOut);
    ASSERT_TRUE(built.ok) << built.detail;
    ASSERT_TRUE(built.signature.byRefOut);

    DbpCallContext ctx = TestContext();
    auto result = dbp::plugin::EmitCallThunk(built.signature, {&ctx, &CaptureInvoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    Capture cap;
    cap.count = 2;
    cap.ret.type = kDbpString;
    cap.ret.as.str = 0x1234ULL;
    g_capture = &cap;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);

    using Fn = uint64_t (*)(int32_t, uint64_t);
    const uint64_t got = reinterpret_cast<Fn>(mem)(9, 0xAABBCCDDEEFF0011ULL);
    g_capture = nullptr;

    ASSERT_TRUE(cap.called);
    EXPECT_EQ(cap.oldDestStrSeen, 0u);
    EXPECT_EQ(static_cast<int32_t>(cap.args[0].bits), 9);
    EXPECT_EQ(cap.args[1].bits, 0xAABBCCDDEEFF0011ULL);
    EXPECT_EQ(got, 0x1234ULL);
}

TEST(PluginThunkTest, ZeroArgStringReturnCapturesHiddenRcx) {
    dbp::plugin::DbpThunkSignature sig;
    sig.returnType = kDbpString;
    DbpCallContext ctx = TestContext();

    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &CaptureInvoke});
    ASSERT_EQ(result.error, dbp::plugin::ThunkError::None) << result.detail;

    Capture cap;
    cap.count = 0;
    cap.ret.type = kDbpString;
    cap.ret.as.str = 0xFEEDFACEULL;
    g_capture = &cap;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, result.code);
    ASSERT_NE(mem, nullptr);

    using Fn = uint64_t (*)(uint64_t);
    EXPECT_EQ(reinterpret_cast<Fn>(mem)(0x0102030405060708ULL), 0xFEEDFACEULL);
    g_capture = nullptr;
    EXPECT_EQ(cap.oldDestStrSeen, 0x0102030405060708ULL);
}

TEST(PluginThunkTest, RejectsTooManyParams) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpInt32, kDbpInt32, kDbpInt32, kDbpInt32, kDbpInt32};
    sig.returnType = kDbpVoid;
    DbpCallContext ctx = TestContext();

    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &CaptureInvoke});
    EXPECT_EQ(result.error, dbp::plugin::ThunkError::TooManyParams);
    EXPECT_TRUE(result.code.empty());
}

TEST(PluginThunkTest, RejectsNullInvokeAndNullContext) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpInt32};
    sig.returnType = kDbpVoid;
    DbpCallContext ctx = TestContext();

    EXPECT_EQ(dbp::plugin::EmitCallThunk(sig, {&ctx, nullptr}).error,
              dbp::plugin::ThunkError::NullInvoke);
    EXPECT_EQ(dbp::plugin::EmitCallThunk(sig, {nullptr, &CaptureInvoke}).error,
              dbp::plugin::ThunkError::NullContext);
}

TEST(PluginThunkTest, RejectsVoidParam) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpVoid};
    sig.returnType = kDbpVoid;
    DbpCallContext ctx = TestContext();

    auto result = dbp::plugin::EmitCallThunk(sig, {&ctx, &CaptureInvoke});
    EXPECT_EQ(result.error, dbp::plugin::ThunkError::VoidParam);
}

TEST(PluginThunkTest, RwxBlockSealsToExecuteRead) {
    std::string error;
    dbp::plugin::RwxBlock block =
        dbp::plugin::RwxBlock::Allocate(64, error);
    ASSERT_TRUE(block.valid()) << error;
    EXPECT_TRUE(block.Seal(error)) << error;

    MEMORY_BASIC_INFORMATION info{};
    ASSERT_NE(VirtualQuery(block.code(), &info, sizeof(info)), 0u);
    EXPECT_EQ(info.Protect & PAGE_EXECUTE_READ, PAGE_EXECUTE_READ);
    EXPECT_EQ(info.Protect & PAGE_READWRITE, 0u);
}

TEST(PluginThunkTest, ThunkArenaPoolsFiveHundredThunksIntoSingleChunk) {
    dbp::plugin::DbpThunkSignature sig;
    sig.params = {kDbpInt32};
    sig.returnType = kDbpInt32;
    struct Echo {
        static DbpStatus Invoke(const DbpCallContext*, const DbpValue* args, DbpValue* ret) {
            ret->type = kDbpInt32;
            ret->as.i32 = args[0].as.i32 + 1;
            return kDbpOk;
        }
    };
    DbpCallContext ctx = TestContext();
    auto emitted = dbp::plugin::EmitCallThunk(sig, {&ctx, &Echo::Invoke});
    ASSERT_TRUE(emitted.ok()) << emitted.detail;

    dbp::plugin::ThunkArena arena;
    void* first = nullptr;
    void* last = nullptr;
    for (int i = 0; i < 500; ++i) {
        std::string err;
        void* p = arena.Emit(emitted.code, err);
        ASSERT_NE(p, nullptr) << err;
        EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % 16u, 0u);
        if (i == 0) first = p;
        last = p;
    }
    EXPECT_EQ(arena.ThunkCount(), 500u);
    EXPECT_EQ(arena.ChunkCount(), 1u);

    MEMORY_BASIC_INFORMATION info{};
    ASSERT_NE(VirtualQuery(first, &info, sizeof(info)), 0u);
    EXPECT_EQ(info.Protect & PAGE_EXECUTE_READ, PAGE_EXECUTE_READ);
    EXPECT_EQ(info.Protect & PAGE_READWRITE, 0u);

    using Fn = int32_t (*)(int32_t);
    EXPECT_EQ(reinterpret_cast<Fn>(first)(41), 42);
    EXPECT_EQ(reinterpret_cast<Fn>(last)(99), 100);
}

TEST(PluginThunkSignatureTest, MapsLegacyLettersToDbpTypes) {
    auto result = dbp::plugin::BuildThunkSignature("LS", kDbpInt32);
    ASSERT_TRUE(result.ok) << result.detail;
    ASSERT_EQ(result.signature.params.size(), 2u);
    EXPECT_EQ(result.signature.params[0], kDbpInt32);
    EXPECT_EQ(result.signature.params[1], kDbpString);
    EXPECT_EQ(result.signature.returnType, kDbpInt32);
}

TEST(PluginThunkSignatureTest, EmptyAndZeroMeanNoParams) {
    EXPECT_TRUE(dbp::plugin::BuildThunkSignature("", kDbpVoid).ok);
    EXPECT_TRUE(dbp::plugin::BuildThunkSignature("0", kDbpVoid).ok);
    EXPECT_TRUE(dbp::plugin::BuildThunkSignature(nullptr, kDbpVoid).ok);
}

TEST(PluginThunkSignatureTest, RejectsUnknownLetters) {
    EXPECT_FALSE(dbp::plugin::BuildThunkSignature("Q", kDbpVoid).ok);
}

TEST(PluginThunkSignatureTest, MapsArrayHandleAndAnyToFull64BitTypes) {
    auto result = dbp::plugin::BuildThunkSignature("LHX", kDbpArrayHandle);
    ASSERT_TRUE(result.ok) << result.detail;
    ASSERT_EQ(result.signature.params.size(), 3u);
    EXPECT_EQ(result.signature.params[0], kDbpInt32);
    EXPECT_EQ(result.signature.params[1], kDbpArrayHandle);
    EXPECT_EQ(result.signature.params[2], kDbpAny);
    EXPECT_EQ(result.signature.returnType, kDbpArrayHandle);

    DbpCallContext ctx = TestContext();
    auto emitted = dbp::plugin::EmitCallThunk(result.signature, {&ctx, &CaptureInvoke});
    ASSERT_TRUE(emitted.ok()) << emitted.detail;

    Capture cap;
    cap.count = 3;
    cap.ret.type = kDbpArrayHandle;
    cap.ret.as.arr = 0xAAAABBBBCCCCDDDDULL;
    g_capture = &cap;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, emitted.code);
    ASSERT_NE(mem, nullptr);
    using Fn = uint64_t (*)(int32_t, uint64_t, uint64_t);
    const uint64_t got = reinterpret_cast<Fn>(mem)(
        5, 0x1122334455667788ULL, 0xFEDCBA9876543210ULL);
    g_capture = nullptr;

    ASSERT_TRUE(cap.called);
    EXPECT_EQ(cap.args[1].type, kDbpArrayHandle);
    EXPECT_EQ(cap.args[1].bits, 0x1122334455667788ULL);
    EXPECT_EQ(cap.args[2].type, kDbpAny);
    EXPECT_EQ(cap.args[2].bits, 0xFEDCBA9876543210ULL);
    EXPECT_EQ(got, 0xAAAABBBBCCCCDDDDULL);
}

TEST(PluginThunkSignatureTest, SignatureDrivesEmissionEndToEnd) {
    auto built = dbp::plugin::BuildThunkSignature("SL", kDbpInt32);
    ASSERT_TRUE(built.ok) << built.detail;

    struct EchoSecond {
        static DbpStatus Invoke(const DbpCallContext*, const DbpValue* args, DbpValue* ret) {
            ret->type = kDbpInt32;
            ret->as.i32 = args[1].as.i32;
            return kDbpOk;
        }
    };
    DbpCallContext ctx{};
    auto emitted = dbp::plugin::EmitCallThunk(built.signature, {&ctx, &EchoSecond::Invoke});
    ASSERT_TRUE(emitted.ok()) << emitted.detail;

    dbp::plugin::ThunkArena arena;
    void* mem = EmitToArena(arena, emitted.code);
    ASSERT_NE(mem, nullptr);
    using Fn = int32_t (*)(uint64_t, int32_t);
    EXPECT_EQ(reinterpret_cast<Fn>(mem)(0xDEADULL, -7), -7);
}
