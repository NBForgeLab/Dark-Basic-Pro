// test_core_string_perf_safety.cpp
// Safety, correctness, and throughput tests for DBProCore.dll hot string and
// array routines (EqualLSS, GreaterLSS, LessLSS, NotEqualLSS, GreaterEqualLSS,
// LessEqualLSS, AddSSS, EquateSS, ArrayCount, cursor ops, DimDDD/ReDimCore).
//
// Set DBP_CORE_DLL_PATH to target a specific DBProCore.dll (e.g. baseline vs
// rebuilt Release binary); otherwise loads plugins/DBProCore.dll or
// DBProCore.dll matching test_array_direct_layout.cpp.

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

#pragma pack(push, 4)
struct TestDBProArrayHeader {
	uint32_t dimensions[9];
	uint32_t magic;
	uint32_t size;
	uint32_t itemSize;
	uint32_t typeId;
	uint32_t cursor;
};
#pragma pack(pop)
static_assert(sizeof(TestDBProArrayHeader) == 56, "DBProArrayHeader must be 56 bytes");

constexpr uint32_t kTestArrayMagic = 0xDB574152u;
constexpr DWORD_PTR kMinInvalidLow = 0x10000u;
constexpr DWORD_PTR kKernelBoundary = 0x00007FFFFFFFFFFFULL;
constexpr DWORD_PTR kKernelPtr = 0xFFFF800000000000ULL;

// Read-only fake header placed in .rdata to confirm DeleteArray never frees
// image memory even when kDBProArrayMagic and valid itemSize match.
struct AlignRdataArrayBlock {
	TestDBProArrayHeader header;
	uint32_t data[4];
};
const AlignRdataArrayBlock kRdataFakeArray = {
	{ { 4u, 0, 0, 0, 0, 0, 0, 0, 0 }, kTestArrayMagic, 4u, 4u, 1u, 0u },
	{ 10u, 20u, 30u, 40u }
};

class ScopedVirtualAlloc {
public:
	ScopedVirtualAlloc(SIZE_T size, DWORD allocType, DWORD protect)
		: ptr_(VirtualAlloc(nullptr, size, allocType, protect)) {}
	~ScopedVirtualAlloc() {
		if (ptr_) {
			VirtualFree(ptr_, 0, MEM_RELEASE);
		}
	}
	ScopedVirtualAlloc(const ScopedVirtualAlloc&) = delete;
	ScopedVirtualAlloc& operator=(const ScopedVirtualAlloc&) = delete;
	void* get() const noexcept { return ptr_; }
	DWORD_PTR addr() const noexcept { return reinterpret_cast<DWORD_PTR>(ptr_); }
private:
	void* ptr_ = nullptr;
};

static DWORD_PTR GetUnmappedAddress() {
	void* p = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
	EXPECT_NE(p, nullptr);
	const DWORD_PTR addr = reinterpret_cast<DWORD_PTR>(p);
	EXPECT_TRUE(VirtualFree(p, 0, MEM_RELEASE));
	return addr;
}

class DBProCoreStringArrayFixture : public ::testing::Test {
protected:
	using PFN_PassStructurePatterns = void (*)(LPVOID, DWORD);
	using PFN_CreateSingleString = void (*)(DWORD_PTR*, DWORD);
	using PFN_FreeSS = DWORD_PTR (*)(DWORD_PTR);
	using PFN_CmpSS = DWORD (*)(DWORD_PTR, DWORD_PTR);
	using PFN_AddSSS = DWORD_PTR (*)(DWORD_PTR, DWORD_PTR, DWORD_PTR);
	using PFN_EquateSS = DWORD_PTR (*)(DWORD_PTR, DWORD_PTR);
	using PFN_DimDDD = DWORD_PTR (*)(DWORD_PTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD);
	using PFN_ReDimCore = DWORD_PTR (*)(DWORD_PTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD);
	using PFN_UnDimDD = DWORD_PTR (*)(DWORD_PTR);
	using PFN_DeleteArray = void (*)(DWORD_PTR);
	using PFN_ArrayCount = DWORD (*)(DWORD_PTR);
	using PFN_ArrayIndexValid = DWORD (*)(DWORD_PTR);
	using PFN_ArrayVoid = void (*)(DWORD_PTR);

	HMODULE hCore = nullptr;
	PFN_PassStructurePatterns pPassStructurePatterns = nullptr;
	PFN_CreateSingleString pCreateSingleString = nullptr;
	PFN_FreeSS pFreeSS = nullptr;
	PFN_CmpSS pEqualLSS = nullptr;
	PFN_CmpSS pGreaterLSS = nullptr;
	PFN_CmpSS pLessLSS = nullptr;
	PFN_CmpSS pNotEqualLSS = nullptr;
	PFN_CmpSS pGreaterEqualLSS = nullptr;
	PFN_CmpSS pLessEqualLSS = nullptr;
	PFN_AddSSS pAddSSS = nullptr;
	PFN_EquateSS pEquateSS = nullptr;
	PFN_DimDDD pDimDDD = nullptr;
	PFN_ReDimCore pReDimCore = nullptr;
	PFN_UnDimDD pUnDimDD = nullptr;
	PFN_DeleteArray pDeleteArray = nullptr;
	PFN_ArrayCount pArrayCount = nullptr;
	PFN_ArrayIndexValid pArrayIndexValid = nullptr;
	PFN_ArrayVoid pArrayIndexToTop = nullptr;
	PFN_ArrayVoid pArrayIndexToBottom = nullptr;
	PFN_ArrayVoid pNextArrayIndex = nullptr;
	PFN_ArrayVoid pPreviousArrayIndex = nullptr;

	void SetUp() override {
		char envPath[MAX_PATH] = {};
		const DWORD envLen = GetEnvironmentVariableA("DBP_CORE_DLL_PATH", envPath, MAX_PATH);
		if (envLen > 0 && envLen < MAX_PATH) {
			hCore = LoadLibraryA(envPath);
		} else {
			hCore = LoadLibraryA("plugins/DBProCore.dll");
			if (!hCore) {
				hCore = LoadLibraryA("DBProCore.dll");
			}
		}
		ASSERT_NE(hCore, nullptr) << "Failed to load DBProCore.dll";

		auto load = [this](const char* name) -> FARPROC {
			return GetProcAddress(hCore, name);
		};

		pPassStructurePatterns = reinterpret_cast<PFN_PassStructurePatterns>(load("?PassStructurePatterns@@YAXPEAXK@Z"));
		pCreateSingleString = reinterpret_cast<PFN_CreateSingleString>(load("?CreateSingleString@@YAXPEA_KK@Z"));
		pFreeSS = reinterpret_cast<PFN_FreeSS>(load("?FreeSS@@YA_K_K@Z"));
		pEqualLSS = reinterpret_cast<PFN_CmpSS>(load("?EqualLSS@@YAK_K0@Z"));
		pGreaterLSS = reinterpret_cast<PFN_CmpSS>(load("?GreaterLSS@@YAK_K0@Z"));
		pLessLSS = reinterpret_cast<PFN_CmpSS>(load("?LessLSS@@YAK_K0@Z"));
		pNotEqualLSS = reinterpret_cast<PFN_CmpSS>(load("?NotEqualLSS@@YAK_K0@Z"));
		pGreaterEqualLSS = reinterpret_cast<PFN_CmpSS>(load("?GreaterEqualLSS@@YAK_K0@Z"));
		pLessEqualLSS = reinterpret_cast<PFN_CmpSS>(load("?LessEqualLSS@@YAK_K0@Z"));
		pAddSSS = reinterpret_cast<PFN_AddSSS>(load("?AddSSS@@YA_K_K00@Z"));
		pEquateSS = reinterpret_cast<PFN_EquateSS>(load("?EquateSS@@YA_K_K0@Z"));
		pDimDDD = reinterpret_cast<PFN_DimDDD>(load("?DimDDD@@YA_K_KKKKKKKKKKK@Z"));
		pReDimCore = reinterpret_cast<PFN_ReDimCore>(load("?ReDimCore@@YA_K_KKKKKKKKKKK@Z"));
		pUnDimDD = reinterpret_cast<PFN_UnDimDD>(load("?UnDimDD@@YA_K_K@Z"));
		pDeleteArray = reinterpret_cast<PFN_DeleteArray>(load("?DeleteArray@@YAX_K@Z"));
		pArrayCount = reinterpret_cast<PFN_ArrayCount>(load("?ArrayCount@@YAK_K@Z"));
		pArrayIndexValid = reinterpret_cast<PFN_ArrayIndexValid>(load("?ArrayIndexValid@@YAK_K@Z"));
		pArrayIndexToTop = reinterpret_cast<PFN_ArrayVoid>(load("?ArrayIndexToTop@@YAX_K@Z"));
		pArrayIndexToBottom = reinterpret_cast<PFN_ArrayVoid>(load("?ArrayIndexToBottom@@YAX_K@Z"));
		pNextArrayIndex = reinterpret_cast<PFN_ArrayVoid>(load("?NextArrayIndex@@YAX_K@Z"));
		pPreviousArrayIndex = reinterpret_cast<PFN_ArrayVoid>(load("?PreviousArrayIndex@@YAX_K@Z"));

		ASSERT_NE(pPassStructurePatterns, nullptr);
		ASSERT_NE(pCreateSingleString, nullptr);
		ASSERT_NE(pFreeSS, nullptr);
		ASSERT_NE(pEqualLSS, nullptr);
		ASSERT_NE(pGreaterLSS, nullptr);
		ASSERT_NE(pLessLSS, nullptr);
		ASSERT_NE(pNotEqualLSS, nullptr);
		ASSERT_NE(pGreaterEqualLSS, nullptr);
		ASSERT_NE(pLessEqualLSS, nullptr);
		ASSERT_NE(pAddSSS, nullptr);
		ASSERT_NE(pEquateSS, nullptr);
		ASSERT_NE(pDimDDD, nullptr);
		ASSERT_NE(pReDimCore, nullptr);
		ASSERT_NE(pUnDimDD, nullptr);
		ASSERT_NE(pDeleteArray, nullptr);
		ASSERT_NE(pArrayCount, nullptr);
		ASSERT_NE(pArrayIndexValid, nullptr);
		ASSERT_NE(pArrayIndexToTop, nullptr);
		ASSERT_NE(pArrayIndexToBottom, nullptr);
		ASSERT_NE(pNextArrayIndex, nullptr);
		ASSERT_NE(pPreviousArrayIndex, nullptr);
	}

	void TearDown() override {
		if (pPassStructurePatterns) {
			pPassStructurePatterns(nullptr, 0);
		}
		if (hCore) {
			FreeLibrary(hCore);
			hCore = nullptr;
		}
	}

	DWORD_PTR AllocCoreString(const char* text) {
		DWORD_PTR ptr = 0;
		const size_t len = strlen(text);
		pCreateSingleString(&ptr, static_cast<DWORD>(len));
		if (ptr) {
			memcpy(reinterpret_cast<char*>(ptr), text, len + 1);
		}
		return ptr;
	}

	static DWORD_PTR Lit(const char* s) {
		return reinterpret_cast<DWORD_PTR>(s);
	}
};

} // namespace

TEST_F(DBProCoreStringArrayFixture, StringComparisonsHandleLiteralsStackHeapAndEmpty) {
	const char* litA = "alpha";
	const char* litA2 = "alpha";
	char stackA[] = "alpha";
	char stackB[] = "beta";
	char stackEmpty[] = "";
	DWORD_PTR heapA = AllocCoreString("alpha");
	DWORD_PTR heapB = AllocCoreString("beta");
	DWORD_PTR heapEmpty = AllocCoreString("");

	EXPECT_EQ(pEqualLSS(Lit(litA), Lit(litA2)), 1u);
	EXPECT_EQ(pEqualLSS(Lit(litA), Lit(stackA)), 1u);
	EXPECT_EQ(pEqualLSS(Lit(litA), heapA), 1u);
	EXPECT_EQ(pEqualLSS(heapA, Lit(stackA)), 1u);
	EXPECT_EQ(pEqualLSS(Lit(stackEmpty), heapEmpty), 1u);
	EXPECT_EQ(pEqualLSS(Lit(""), heapEmpty), 1u);
	EXPECT_EQ(pEqualLSS(heapA, heapB), 0u);

	EXPECT_EQ(pNotEqualLSS(Lit(litA), heapB), 1u);
	EXPECT_EQ(pNotEqualLSS(Lit(litA), heapA), 0u);

	EXPECT_EQ(pLessLSS(heapA, heapB), 1u);
	EXPECT_EQ(pLessLSS(heapB, heapA), 0u);
	EXPECT_EQ(pLessLSS(heapA, Lit(stackA)), 0u);
	EXPECT_EQ(pLessLSS(Lit("abc"), Lit("abcd")), 1u);

	EXPECT_EQ(pGreaterLSS(Lit(stackB), heapA), 1u);
	EXPECT_EQ(pGreaterLSS(heapA, Lit(stackB)), 0u);
	EXPECT_EQ(pGreaterLSS(Lit("abcd"), Lit("abc")), 1u);

	EXPECT_EQ(pGreaterEqualLSS(heapA, Lit(stackA)), 1u);
	EXPECT_EQ(pGreaterEqualLSS(heapB, heapA), 1u);
	EXPECT_EQ(pGreaterEqualLSS(heapA, heapB), 0u);

	EXPECT_EQ(pLessEqualLSS(heapA, Lit(stackA)), 1u);
	EXPECT_EQ(pLessEqualLSS(heapA, heapB), 1u);
	EXPECT_EQ(pLessEqualLSS(heapB, heapA), 0u);

	pFreeSS(heapA);
	pFreeSS(heapB);
	pFreeSS(heapEmpty);
}

TEST_F(DBProCoreStringArrayFixture, StringComparisonsHandleInvalidAndPageBoundaryPointersSafely) {
	const DWORD_PTR unmapped = GetUnmappedAddress();
	ScopedVirtualAlloc reserved(4096, MEM_RESERVE, PAGE_NOACCESS);
	ASSERT_NE(reserved.get(), nullptr);
	ScopedVirtualAlloc noAccess(4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
	ASSERT_NE(noAccess.get(), nullptr);

	// 2-page region: page 0 is readable and ends with non-NUL bytes; page 1 is PAGE_NOACCESS.
	ScopedVirtualAlloc boundary(8192, MEM_RESERVE, PAGE_NOACCESS);
	ASSERT_NE(boundary.get(), nullptr);
	ASSERT_NE(VirtualAlloc(boundary.get(), 4096, MEM_COMMIT, PAGE_READWRITE), nullptr);
	char* boundaryStart = static_cast<char*>(boundary.get()) + 4096 - 4;
	memcpy(boundaryStart, "abcd", 4);
	const DWORD_PTR boundaryPtr = reinterpret_cast<DWORD_PTR>(boundaryStart);

	const DWORD_PTR invalidPtrs[] = {
		0u,
		1u,
		0x100u,
		kMinInvalidLow,
		kKernelBoundary,
		kKernelPtr,
		~static_cast<DWORD_PTR>(0u),
		unmapped,
		reserved.addr(),
		noAccess.addr(),
	};

	for (DWORD_PTR bad : invalidPtrs) {
		EXPECT_EQ(pEqualLSS(bad, Lit("")), 1u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pEqualLSS(Lit(""), bad), 1u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pEqualLSS(bad, bad), 1u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pEqualLSS(bad, Lit("abc")), 0u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pEqualLSS(Lit("abc"), bad), 0u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pNotEqualLSS(bad, Lit("abc")), 1u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pNotEqualLSS(bad, Lit("")), 0u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pLessLSS(bad, Lit("abc")), 1u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pGreaterLSS(Lit("abc"), bad), 1u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pLessLSS(Lit("abc"), bad), 0u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pGreaterLSS(bad, Lit("abc")), 0u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pLessEqualLSS(bad, Lit("")), 1u) << "bad=" << std::hex << bad;
		EXPECT_EQ(pGreaterEqualLSS(bad, Lit("")), 1u) << "bad=" << std::hex << bad;
	}

	// Unterminated string crossing into an uncommitted page must not crash.
	EXPECT_EQ(pEqualLSS(boundaryPtr, Lit("abcdef")), 0u);
	EXPECT_EQ(pEqualLSS(Lit("abcdef"), boundaryPtr), 0u);
	(void)pGreaterLSS(boundaryPtr, Lit("abc"));
	(void)pLessLSS(boundaryPtr, Lit("abc"));

	// Guard page checks (fresh guard page per call) must preserve exact ""
	// mapping and total-order consistency without re-reading the cleared page.
	{
		ScopedVirtualAlloc g1(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g1.get(), nullptr);
		EXPECT_EQ(pEqualLSS(g1.addr(), Lit("")), 1u);
	}
	{
		ScopedVirtualAlloc g2(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g2.get(), nullptr);
		EXPECT_EQ(pEqualLSS(Lit(""), g2.addr()), 1u);
	}
	{
		ScopedVirtualAlloc g3(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g3.get(), nullptr);
		EXPECT_EQ(pNotEqualLSS(g3.addr(), Lit("")), 0u);
	}
	{
		ScopedVirtualAlloc g4(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g4.get(), nullptr);
		EXPECT_EQ(pLessEqualLSS(g4.addr(), Lit("")), 1u);
	}
	{
		ScopedVirtualAlloc g5(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g5.get(), nullptr);
		EXPECT_EQ(pGreaterEqualLSS(g5.addr(), Lit("")), 1u);
	}
	{
		ScopedVirtualAlloc g6(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g6.get(), nullptr);
		EXPECT_EQ(pLessLSS(g6.addr(), Lit("abc")), 1u);
	}
	{
		ScopedVirtualAlloc g7(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g7.get(), nullptr);
		EXPECT_EQ(pGreaterLSS(Lit("abc"), g7.addr()), 1u);
	}
	{
		ScopedVirtualAlloc g8(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g8.get(), nullptr);
		EXPECT_EQ(pEqualLSS(g8.addr(), Lit("abc")), 0u);
	}
	{
		ScopedVirtualAlloc g9(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g9.get(), nullptr);
		EXPECT_EQ(pNotEqualLSS(g9.addr(), Lit("abc")), 1u);
	}
	{
		ScopedVirtualAlloc g10(4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
		ASSERT_NE(g10.get(), nullptr);
		EXPECT_EQ(pEqualLSS(g10.addr(), g10.addr()), 1u);
	}
}

TEST_F(DBProCoreStringArrayFixture, AddSSSAndEquateSSHandleValidEmptyAndInvalidPointers) {
	const DWORD_PTR unmapped = GetUnmappedAddress();
	ScopedVirtualAlloc boundary(8192, MEM_RESERVE, PAGE_NOACCESS);
	ASSERT_NE(boundary.get(), nullptr);
	ASSERT_NE(VirtualAlloc(boundary.get(), 4096, MEM_COMMIT, PAGE_READWRITE), nullptr);
	char* boundaryStart = static_cast<char*>(boundary.get()) + 4096 - 4;
	memcpy(boundaryStart, "xyzw", 4);
	const DWORD_PTR boundaryPtr = reinterpret_cast<DWORD_PTR>(boundaryStart);

	// EquateSS from literal, heap, empty, NULL, invalid
	DWORD_PTR s = pEquateSS(0, Lit("hello"));
	ASSERT_NE(s, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(s), "hello");

	s = pEquateSS(s, Lit("world!"));
	ASSERT_NE(s, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(s), "world!");

	s = pEquateSS(s, Lit(""));
	ASSERT_NE(s, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(s), "");

	s = pEquateSS(s, 0);
	ASSERT_NE(s, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(s), "");

	s = pEquateSS(s, unmapped);
	ASSERT_NE(s, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(s), "");

	s = pEquateSS(s, boundaryPtr);
	ASSERT_NE(s, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(s), "");

	// Passing a static literal as dwDestStr must not free/corrupt it.
	const DWORD_PTR fromLitDest = pEquateSS(Lit("static_dest"), Lit("copied"));
	ASSERT_NE(fromLitDest, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(fromLitDest), "copied");
	pFreeSS(fromLitDest);

	// AddSSS normal, empty, NULL, invalid, boundary
	DWORD_PTR c = pAddSSS(0, Lit("foo"), Lit("bar"));
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "foobar");

	c = pAddSSS(c, c, Lit("_baz"));
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "foobar_baz");

	c = pAddSSS(c, 0, Lit("only_b"));
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "only_b");

	c = pAddSSS(c, Lit("only_a"), unmapped);
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "only_a");

	c = pAddSSS(c, unmapped, 0);
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "");

	c = pAddSSS(c, boundaryPtr, Lit("ok"));
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "ok");

	c = pAddSSS(c, Lit("ok"), boundaryPtr);
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "ok");

	c = pAddSSS(c, boundaryPtr, boundaryPtr);
	ASSERT_NE(c, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(c), "");

	// Static literal as dwRetStr must be safe.
	const DWORD_PTR cStatic = pAddSSS(Lit("static_ret"), Lit("a"), Lit("b"));
	ASSERT_NE(cStatic, 0u);
	EXPECT_STREQ(reinterpret_cast<const char*>(cStatic), "ab");
	pFreeSS(cStatic);

	pFreeSS(c);
	pFreeSS(s);
}

TEST_F(DBProCoreStringArrayFixture, DynamicStringRegistryThreadSafetyAndStaticLiteralSafety) {
	// Freeing static literals repeatedly must stay a safe no-op.
	const char* staticLit = "immutable_rdata_literal";
	EXPECT_EQ(pFreeSS(Lit(staticLit)), 0u);
	EXPECT_EQ(pFreeSS(Lit(staticLit)), 0u);

	constexpr int kThreads = 4;
	constexpr int kItersPerThread = 5000;
	std::vector<std::thread> workers;
	workers.reserve(kThreads);
	for (int t = 0; t < kThreads; ++t) {
		workers.emplace_back([this, t, staticLit]() {
			const std::string tag = "t" + std::to_string(t) + "_";
			const std::string expected = tag + "payload";
			DWORD_PTR s = 0;
			for (int i = 0; i < kItersPerThread; ++i) {
				s = pAddSSS(s, Lit(tag.c_str()), Lit("payload"));
				ASSERT_NE(s, 0u);
				EXPECT_EQ(pEqualLSS(s, Lit(expected.c_str())), 1u);
				if ((i & 7) == 0) {
					EXPECT_EQ(pFreeSS(Lit(staticLit)), 0u);
					s = pEquateSS(s, Lit("reset"));
					ASSERT_NE(s, 0u);
					EXPECT_EQ(pEqualLSS(s, Lit("reset")), 1u);
				}
			}
			EXPECT_EQ(pFreeSS(s), 0u);
			// Double-free on a previously freed pointer must be safe only when null;
			// verify freeing a live batch of interleaved pointers exercises
			// hash-table backward-shift deletion thoroughly.
			DWORD_PTR batch[32] = {};
			for (int k = 0; k < 32; ++k) {
				batch[k] = pEquateSS(0, Lit(expected.c_str()));
				ASSERT_NE(batch[k], 0u);
			}
			for (int k = 0; k < 32; k += 2) {
				EXPECT_EQ(pFreeSS(batch[k]), 0u);
			}
			for (int k = 1; k < 32; k += 2) {
				EXPECT_EQ(pEqualLSS(batch[k], Lit(expected.c_str())), 1u);
				EXPECT_EQ(pFreeSS(batch[k]), 0u);
			}
		});
	}
	for (auto& w : workers) {
		w.join();
	}
}

TEST_F(DBProCoreStringArrayFixture, ArrayCountAndLifecycleSafetyAndResizing) {
	constexpr DWORD kInvalidCount = static_cast<DWORD>(-1);
	const DWORD_PTR unmapped = GetUnmappedAddress();
	ScopedVirtualAlloc noAccess(4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
	ASSERT_NE(noAccess.get(), nullptr);

	// Invalid handles (including tiny pointers that underflow - 56)
	EXPECT_EQ(pArrayCount(0), kInvalidCount);
	EXPECT_EQ(pArrayCount(16), kInvalidCount);
	EXPECT_EQ(pArrayCount(56), kInvalidCount);
	EXPECT_EQ(pArrayCount(kMinInvalidLow), kInvalidCount);
	EXPECT_EQ(pArrayCount(kKernelBoundary), kInvalidCount);
	EXPECT_EQ(pArrayCount(kKernelPtr), kInvalidCount);
	EXPECT_EQ(pArrayCount(unmapped + 56), kInvalidCount);
	EXPECT_EQ(pArrayCount(noAccess.addr() + 56), kInvalidCount);

	// Non-array heap and stack buffers (no magic)
	std::vector<uint8_t> rawHeap(256, 0xAA);
	uint8_t rawStack[256];
	memset(rawStack, 0x55, sizeof(rawStack));
	EXPECT_EQ(pArrayCount(reinterpret_cast<DWORD_PTR>(rawHeap.data() + sizeof(TestDBProArrayHeader))), kInvalidCount);
	EXPECT_EQ(pArrayCount(reinterpret_cast<DWORD_PTR>(rawStack + sizeof(TestDBProArrayHeader))), kInvalidCount);

	// Corrupt header with matching magic but invalid itemSize == 0 must be rejected.
	TestDBProArrayHeader badItemHeader{};
	badItemHeader.magic = kTestArrayMagic;
	badItemHeader.size = 10;
	badItemHeader.itemSize = 0;
	EXPECT_EQ(pArrayCount(reinterpret_cast<DWORD_PTR>(&badItemHeader + 1)), kInvalidCount);

	// DeleteArray on fake .rdata array must NOT attempt delete[] on image memory.
	pDeleteArray(reinterpret_cast<DWORD_PTR>(kRdataFakeArray.data));

	// Valid integer array + cursor navigation
	constexpr DWORD kIntType = 4u * 4096u + 1u;
	DWORD_PTR intArr = pDimDDD(0, kIntType, 9, 0, 0, 0, 0, 0, 0, 0, 0);
	ASSERT_NE(intArr, 0u);
	EXPECT_EQ(pArrayCount(intArr), 9u);

	pArrayIndexToTop(intArr);
	EXPECT_EQ(pArrayIndexValid(intArr), 1u);
	pPreviousArrayIndex(intArr);
	EXPECT_EQ(pArrayIndexValid(intArr), 0u);
	pArrayIndexToBottom(intArr);
	EXPECT_EQ(pArrayIndexValid(intArr), 1u);
	pNextArrayIndex(intArr);
	EXPECT_EQ(pArrayIndexValid(intArr), 0u);

	// UnDimDD frees and clears magic; subsequent ArrayCount/UnDimDD must be safe.
	EXPECT_EQ(pUnDimDD(intArr), 0u);
	EXPECT_EQ(pArrayCount(intArr), kInvalidCount);
	EXPECT_EQ(pUnDimDD(intArr), 0u);

	// String array DimDDD -> ReDimCore grow -> shrink -> UnDimDD
	constexpr DWORD kStrType = 8u * 4096u + 2u;
	DWORD_PTR strArr = pDimDDD(0, kStrType, 2, 0, 0, 0, 0, 0, 0, 0, 0);
	ASSERT_NE(strArr, 0u);
	EXPECT_EQ(pArrayCount(strArr), 2u);
	auto* strSlots = reinterpret_cast<DWORD_PTR*>(strArr);
	strSlots[0] = AllocCoreString("alpha");
	strSlots[1] = AllocCoreString("beta");
	strSlots[2] = AllocCoreString("gamma");

	strArr = pReDimCore(strArr, kStrType, 4, 0, 0, 0, 0, 0, 0, 0, 0);
	ASSERT_NE(strArr, 0u);
	EXPECT_EQ(pArrayCount(strArr), 4u);
	strSlots = reinterpret_cast<DWORD_PTR*>(strArr);
	EXPECT_STREQ(reinterpret_cast<const char*>(strSlots[0]), "alpha");
	EXPECT_STREQ(reinterpret_cast<const char*>(strSlots[2]), "gamma");
	EXPECT_EQ(strSlots[3], 0u);
	strSlots[4] = AllocCoreString("omega");

	strArr = pReDimCore(strArr, kStrType, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	ASSERT_NE(strArr, 0u);
	EXPECT_EQ(pArrayCount(strArr), 1u);
	strSlots = reinterpret_cast<DWORD_PTR*>(strArr);
	EXPECT_STREQ(reinterpret_cast<const char*>(strSlots[0]), "alpha");
	EXPECT_STREQ(reinterpret_cast<const char*>(strSlots[1]), "beta");
	EXPECT_EQ(pUnDimDD(strArr), 0u);

	// UDT-with-string array DimDDD -> ReDimCore -> UnDimDD
	static char kPattern[] = "PerfUdt:9:LS:";
	pPassStructurePatterns(kPattern, static_cast<DWORD>(strlen(kPattern) + 1));
	constexpr DWORD kUdtSize = 16u;
	constexpr DWORD kUdtType = kUdtSize * 4096u + 9u;
	DWORD_PTR udtArr = pDimDDD(0, kUdtType, 3, 0, 0, 0, 0, 0, 0, 0, 0);
	ASSERT_NE(udtArr, 0u);
	EXPECT_EQ(pArrayCount(udtArr), 3u);
	auto* udtBase = reinterpret_cast<char*>(udtArr);
	for (int i = 0; i < 4; ++i) {
		*reinterpret_cast<uint64_t*>(udtBase + i * kUdtSize) = static_cast<uint64_t>(100 + i);
		*reinterpret_cast<DWORD_PTR*>(udtBase + i * kUdtSize + 8) = AllocCoreString(("u" + std::to_string(i)).c_str());
	}
	udtArr = pReDimCore(udtArr, kUdtType, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	ASSERT_NE(udtArr, 0u);
	EXPECT_EQ(pArrayCount(udtArr), 1u);
	udtBase = reinterpret_cast<char*>(udtArr);
	EXPECT_EQ(*reinterpret_cast<uint64_t*>(udtBase + 0), 100u);
	EXPECT_STREQ(*reinterpret_cast<const char**>(udtBase + 8), "u0");
	EXPECT_EQ(*reinterpret_cast<uint64_t*>(udtBase + kUdtSize), 101u);
	EXPECT_STREQ(*reinterpret_cast<const char**>(udtBase + kUdtSize + 8), "u1");
	EXPECT_EQ(pUnDimDD(udtArr), 0u);
}

TEST_F(DBProCoreStringArrayFixture, HotPathThroughputBenchmark) {
	using Clock = std::chrono::steady_clock;
	constexpr int kCmpIters = 500000;
	constexpr int kArrayIters = 500000;
	constexpr int kMutIters = 100000;

	const DWORD_PTR a = AllocCoreString("entitybank\\ww2\\characters\\officer.fpe");
	const DWORD_PTR b = AllocCoreString("entitybank\\ww2\\characters\\soldier.fpe");
	const DWORD_PTR c = AllocCoreString("entitybank\\ww2\\characters\\officer.fpe");
	const DWORD_PTR litPrefix = Lit("texturebank\\ww2\\");
	const DWORD_PTR litSuffix = Lit("metal_panel_d2.dds");

	constexpr DWORD kIntType = 4u * 4096u + 1u;
	const DWORD_PTR arr = pDimDDD(0, kIntType, 64, 0, 0, 0, 0, 0, 0, 0, 0);
	ASSERT_NE(arr, 0u);

	volatile DWORD sinkDword = 0;
	volatile DWORD_PTR sinkPtr = 0;

	// Warmup
	for (int i = 0; i < 1000; ++i) {
		sinkDword = pEqualLSS(a, b);
		sinkDword = pArrayCount(arr);
	}

	const auto tEq0 = Clock::now();
	for (int i = 0; i < kCmpIters; ++i) {
		sinkDword += pEqualLSS(a, (i & 1) ? b : c);
	}
	const auto tEq1 = Clock::now();

	const auto tArr0 = Clock::now();
	for (int i = 0; i < kArrayIters; ++i) {
		sinkDword += pArrayCount(arr);
	}
	const auto tArr1 = Clock::now();

	DWORD_PTR addBuf = 0;
	const auto tAdd0 = Clock::now();
	for (int i = 0; i < kMutIters; ++i) {
		addBuf = pAddSSS(addBuf, litPrefix, litSuffix);
	}
	const auto tAdd1 = Clock::now();
	sinkPtr = addBuf;
	pFreeSS(addBuf);

	DWORD_PTR eqBuf = 0;
	const auto tEqs0 = Clock::now();
	for (int i = 0; i < kMutIters; ++i) {
		eqBuf = pEquateSS(eqBuf, a);
	}
	const auto tEqs1 = Clock::now();
	sinkPtr = eqBuf;
	pFreeSS(eqBuf);

	pFreeSS(a);
	pFreeSS(b);
	pFreeSS(c);
	pUnDimDD(arr);

	const double eqMs = std::chrono::duration<double, std::milli>(tEq1 - tEq0).count();
	const double arrMs = std::chrono::duration<double, std::milli>(tArr1 - tArr0).count();
	const double addMs = std::chrono::duration<double, std::milli>(tAdd1 - tAdd0).count();
	const double eqsMs = std::chrono::duration<double, std::milli>(tEqs1 - tEqs0).count();

	const double eqNs = (eqMs * 1e6) / kCmpIters;
	const double arrNs = (arrMs * 1e6) / kArrayIters;
	const double addNs = (addMs * 1e6) / kMutIters;
	const double eqsNs = (eqsMs * 1e6) / kMutIters;

	printf("[PERF] EqualLSS   (%d calls): %8.2f ms (%7.1f ns/op)\n", kCmpIters, eqMs, eqNs);
	printf("[PERF] ArrayCount (%d calls): %8.2f ms (%7.1f ns/op)\n", kArrayIters, arrMs, arrNs);
	printf("[PERF] AddSSS     (%d calls): %8.2f ms (%7.1f ns/op)\n", kMutIters, addMs, addNs);
	printf("[PERF] EquateSS   (%d calls): %8.2f ms (%7.1f ns/op)\n", kMutIters, eqsMs, eqsNs);
	fflush(stdout);
	(void)sinkDword;
	(void)sinkPtr;

	// Zero-syscall regression guards (VirtualQuery baseline is ~1700 ns for
	// EqualLSS and ~2700 ns for ArrayCount).
	EXPECT_LT(eqNs, 150.0) << "EqualLSS appears to be hitting a syscall/lock bottleneck";
	EXPECT_LT(arrNs, 100.0) << "ArrayCount appears to be hitting a syscall/lock bottleneck";
	// AddSSS / EquateSS allocate/free + update DynamicStringRegistry.
	EXPECT_LT(addNs, 5000.0) << "AddSSS latency regressed severely";
	EXPECT_LT(eqsNs, 5000.0) << "EquateSS latency regressed severely";
}
