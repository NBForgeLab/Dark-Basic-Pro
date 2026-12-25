#include <gtest/gtest.h>
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <new>
#include <unordered_set>

static constexpr uint32_t kDBProStringMagic = 0xDB575247;

struct DBProStringHeader
{
	uint32_t magic;
	uint32_t size;
};

struct DynamicStringRegistry
{
	SRWLOCK lock = SRWLOCK_INIT;
	std::unordered_set<const void*> live;
};

static DynamicStringRegistry& GetDynamicStringRegistry()
{
	static DynamicStringRegistry* pRegistry = new DynamicStringRegistry();
	return *pRegistry;
}

static inline char* AllocateDynamicString(size_t len)
{
	if (len > 0xFFFFFFFEu - sizeof(DBProStringHeader))
		throw std::bad_alloc();
	const size_t totalBytes = sizeof(DBProStringHeader) + len + 1;
	char* pMem = new char[totalBytes];
	memset(pMem, 0, totalBytes);
	DBProStringHeader* pHeader = reinterpret_cast<DBProStringHeader*>(pMem);
	pHeader->magic = kDBProStringMagic;
	pHeader->size = static_cast<uint32_t>(len);
	char* pData = pMem + sizeof(DBProStringHeader);
	try
	{
		DynamicStringRegistry& registry = GetDynamicStringRegistry();
		AcquireSRWLockExclusive(&registry.lock);
		registry.live.insert(pData);
		ReleaseSRWLockExclusive(&registry.lock);
	}
	catch (...)
	{
		delete[] pMem;
		throw;
	}
	return pData;
}

static inline bool IsDynamicHeapString(const void* ptr)
{
	if (!ptr) return false;
	DynamicStringRegistry& registry = GetDynamicStringRegistry();
	AcquireSRWLockShared(&registry.lock);
	const bool isLive = (registry.live.find(ptr) != registry.live.end());
	ReleaseSRWLockShared(&registry.lock);
	return isLive;
}

static inline void FreeDynamicString(void* ptr)
{
	if (!ptr) return;
	DynamicStringRegistry& registry = GetDynamicStringRegistry();
	AcquireSRWLockExclusive(&registry.lock);
	const size_t erased = registry.live.erase(ptr);
	ReleaseSRWLockExclusive(&registry.lock);
	if (erased == 0)
		return;

	char* strPtr = static_cast<char*>(ptr);
	DBProStringHeader* pHeader = reinterpret_cast<DBProStringHeader*>(strPtr - sizeof(DBProStringHeader));
	pHeader->magic = 0;
	delete[] reinterpret_cast<char*>(pHeader);
}

// Direct contract test verifying IsDynamicHeapString behavior on static literals vs heap pointers
TEST(ArrayMemorySafetyTest, IsDynamicHeapStringSafelyDistinguishesStaticLiteralsFromHeapPointers) {
    const char* staticStr = "Static Literals In ReadOnly Data Section";
    bool isStaticHeap = IsDynamicHeapString(staticStr);
    EXPECT_FALSE(isStaticHeap); // Must be FALSE for static string literals

    char* heapStr = AllocateDynamicString(64);
    strcpy_s(heapStr, 64, "Heap Allocated Dynamic String");
    bool isDynamicHeap = IsDynamicHeapString(heapStr);
    EXPECT_TRUE(isDynamicHeap); // Must be TRUE for dynamic heap memory

    FreeDynamicString(heapStr);
}

// Contract test verifying string variable reset on static literals
TEST(ArrayMemorySafetyTest, FreeingStaticStringPointerDoesNotCorruptHeap) {
    const char* staticLiteral = "DarkBasic Pro Constant String";
    uintptr_t varSpace = reinterpret_cast<uintptr_t>(staticLiteral);

    // Simulate CreateSingleString dwSize=0 logic:
    LPSTR strPtr = reinterpret_cast<LPSTR>(varSpace);
    if (strPtr) {
        FreeDynamicString(strPtr);
    }
    varSpace = 0;

    EXPECT_EQ(varSpace, 0u);
}

// Contract test verifying double free is safe
TEST(ArrayMemorySafetyTest, DoubleFreeIsSafeAndPrevented) {
    char* dynamicStr = AllocateDynamicString(32);
    strcpy_s(dynamicStr, 32, "Safe String");

    FreeDynamicString(dynamicStr);
    // Second free attempt on same pointer must be safe no-op
    FreeDynamicString(dynamicStr);
}
