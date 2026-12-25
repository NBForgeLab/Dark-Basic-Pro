#include "IPC.h"
#include <cstdio>
#include <cstring>
#include <span>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <cstdlib>

cIPC::~cIPC ( )
{
	if ( m_lpMappedViewOfFile ) UnmapViewOfFile ( m_lpMappedViewOfFile );
	if ( m_hFileMap           ) CloseHandle     ( m_hFileMap           );
	if ( m_hDataMutex         ) CloseHandle     ( m_hDataMutex         );
	if ( m_hDataEvent         ) CloseHandle     ( m_hDataEvent         );

	m_lpMappedViewOfFile = nullptr;
	m_hFileMap           = nullptr;
	m_hDataMutex         = nullptr;
	m_hDataEvent         = nullptr;
	m_lpMem              = nullptr;
}

cIPC::cIPC ( LPCSTR SharedName, DWORD Size, BOOL bHandlesInheritable ) 
	: m_nSize ( 0 ), m_bHandlesInheritable ( bHandlesInheritable )
{
	m_hDataMutex			= nullptr;
	m_hDataEvent			= nullptr;
	m_lpMem					= nullptr;
	m_hFileMap				= nullptr;
	m_lpMappedViewOfFile	= nullptr;
	m_ipcd                  = nullptr;

	if ( SharedName && SharedName[0] )
	{
		const size_t nameLen = strlen ( SharedName );
		// Ensure prefixed MUTEX_/EVENT_ names fit without silent truncation.
		if ( nameLen >= sizeof(m_szFileMapName) || nameLen + 6 >= sizeof(m_szMutexName) || nameLen + 6 >= sizeof(m_szEventName) )
		{
			m_szFileMapName[0] = 0;
			m_szMutexName[0] = 0;
			m_szEventName[0] = 0;
			LastError = ERROR_INVALID_NAME;
			return;
		}
		snprintf ( m_szFileMapName, sizeof(m_szFileMapName), "%s", SharedName );
		snprintf ( m_szMutexName,   sizeof(m_szMutexName),   "MUTEX_%s", SharedName );
		snprintf ( m_szEventName,   sizeof(m_szEventName),   "EVENT_%s", SharedName );
	}
	else
	{
		m_szFileMapName[0] = 0;
		m_szMutexName[0] = 0;
		m_szEventName[0] = 0;
		LastError = ERROR_INVALID_NAME;
		return;
	}

	// Reject integer overflow when adding tInterData header size.
	if ( Size > (std::numeric_limits<DWORD>::max)() - sizeof(tInterData) )
	{
		LastError = ERROR_ARITHMETIC_OVERFLOW;
		return;
	}

	// Open existing mapping first.
	m_hFileMap = OpenFileMappingA ( FILE_MAP_ALL_ACCESS, m_bHandlesInheritable, m_szFileMapName );
	if ( m_hFileMap == nullptr )
	{
		// Size == 0 means open-only: never silently fabricate a 0-capacity mapping.
		if ( Size == 0 )
		{
			LastError = ::GetLastError ( );
			return;
		}

		DWORD dwAccessFlags = PAGE_READWRITE | SEC_COMMIT;
		m_hFileMap = CreateFileMappingA ( INVALID_HANDLE_VALUE, nullptr, dwAccessFlags, 0, Size + sizeof ( tInterData ), m_szFileMapName );
		LastError = ::GetLastError ( );
		if ( m_hFileMap == nullptr )
			return;
	}

	// map view of file
	m_lpMappedViewOfFile = MapViewOfFile ( m_hFileMap, FILE_MAP_ALL_ACCESS, 0, 0, 0 );
	if ( m_lpMappedViewOfFile == nullptr )
	{
		LastError = ::GetLastError ( );
		CloseHandle ( m_hFileMap );
		m_hFileMap = nullptr;
		return;
	}

	// Always validate actual mapped region capacity via VirtualQuery so neither
	// open-only (Size == 0) nor oversized caller Size can escape the mapping.
	MEMORY_BASIC_INFORMATION mbi{};
	if ( VirtualQuery ( m_lpMappedViewOfFile, &mbi, sizeof(mbi) ) != sizeof(mbi) ||
	     mbi.RegionSize <= sizeof(tInterData) )
	{
		LastError = ERROR_INVALID_PARAMETER;
		UnmapViewOfFile ( m_lpMappedViewOfFile );
		CloseHandle ( m_hFileMap );
		m_lpMappedViewOfFile = nullptr;
		m_hFileMap = nullptr;
		return;
	}

	const size_t rawCap = mbi.RegionSize - sizeof(tInterData);
	const DWORD actualCapacity = ( rawCap > (std::numeric_limits<DWORD>::max)() )
		? (std::numeric_limits<DWORD>::max)()
		: static_cast<DWORD>( rawCap );

	if ( Size == 0 )
	{
		m_nSize = actualCapacity;
	}
	else if ( Size > actualCapacity )
	{
		char szDiag[256];
		snprintf(szDiag, sizeof(szDiag), "[Enhancements IPC] Clamping requested size %lu to mapped capacity %lu for '%s'\n",
			Size, actualCapacity, m_szFileMapName);
		OutputDebugStringA(szDiag);
		m_nSize = actualCapacity;
	}
	else
	{
		m_nSize = Size;
	}

	// initialize internal data structure
	m_ipcd = static_cast<tInterData*>( m_lpMappedViewOfFile );

	// initialize buffer exchange memory
	m_lpMem = static_cast<char*>( m_lpMappedViewOfFile ) + sizeof ( tInterData );

	// try to open mutex
	m_hDataMutex = OpenMutexA ( MUTEX_ALL_ACCESS, m_bHandlesInheritable, m_szMutexName );
	if ( m_hDataMutex == nullptr )
	{
		m_hDataMutex = CreateMutexA ( nullptr, FALSE, m_szMutexName );
		if ( m_hDataMutex == nullptr )
		{
			LastError = ::GetLastError ( );
			UnmapViewOfFile   ( m_lpMappedViewOfFile );
			CloseHandle       ( m_hFileMap );
			m_lpMappedViewOfFile = nullptr;
			m_hFileMap           = nullptr;
			m_ipcd               = nullptr;
			m_lpMem              = nullptr;
			m_nSize              = 0;
			return;
		}
	}

	// try to open event
	m_hDataEvent = OpenEventA ( EVENT_ALL_ACCESS, FALSE, m_szEventName );
	if ( m_hDataEvent == nullptr )
	{
		m_hDataEvent = CreateEventA ( nullptr, TRUE, FALSE, m_szEventName );
		if ( m_hDataEvent == nullptr )
		{
			LastError = ::GetLastError ( );
			CloseHandle       ( m_hDataMutex );
			UnmapViewOfFile   ( m_lpMappedViewOfFile );
			CloseHandle       ( m_hFileMap );
			m_hDataMutex         = nullptr;
			m_lpMappedViewOfFile = nullptr;
			m_hFileMap           = nullptr;
			m_ipcd               = nullptr;
			m_lpMem              = nullptr;
			m_nSize              = 0;
			return;
		}
	}

	// success
	LastError = ERROR_SUCCESS;
}

void cIPC::ReceiveBuffer ( LPVOID Buffer, DWORD dwOffset, DWORD Size )
{
	if ( !Buffer || Size == 0 || !m_lpMem || !m_hDataMutex )
	{
		if ( Buffer && Size > 0 )
			memset ( Buffer, 0, Size );
		::SetLastError(ERROR_INVALID_HANDLE);
		return;
	}

	// Strict mathematical bounds checking with 64-bit overflow prevention
	const uint64_t reqEnd = static_cast<uint64_t>(dwOffset) + static_cast<uint64_t>(Size);
	if ( m_nSize == 0 || reqEnd > static_cast<uint64_t>(m_nSize) )
	{
		char szDiag[256];
		snprintf(szDiag, sizeof(szDiag), "[Enhancements IPC] ReceiveBuffer out of bounds in '%s': offset=%lu, size=%lu, capacity=%lu\n",
			m_szFileMapName, dwOffset, Size, m_nSize);
		OutputDebugStringA(szDiag);
		memset ( Buffer, 0, Size );
		::SetLastError(ERROR_BUFFER_OVERFLOW);
		return;
	}

	DWORD dwWait = WaitForSingleObject ( m_hDataMutex, 1000 );
	if ( dwWait != WAIT_OBJECT_0 && dwWait != WAIT_ABANDONED )
	{
		LastError = (dwWait == WAIT_TIMEOUT) ? WAIT_TIMEOUT : ::GetLastError();
		::SetLastError(LastError);
		char szDiag[256];
		snprintf(szDiag, sizeof(szDiag), "[Enhancements IPC] Mutex wait failed (0x%lx, err=%lu) on ReceiveBuffer for '%s'\n",
			dwWait, LastError, m_szMutexName);
		OutputDebugStringA(szDiag);
		if (IsDebuggerPresent() || getenv("DBP_TRACE_ERROR"))
		{
			fputs(szDiag, stderr);
			fflush(stderr);
		}
		memset ( Buffer, 0, Size );
		return;
	}

	// Modern C++20 span copy
	std::span<const std::byte> sourceSpan (
		reinterpret_cast<const std::byte*>(m_lpMem) + dwOffset,
		Size
	);
	std::span<std::byte> destSpan (
		reinterpret_cast<std::byte*>(Buffer),
		Size
	);
	std::ranges::copy(sourceSpan, destSpan.begin());

	ReleaseMutex ( m_hDataMutex );
	LastError = ERROR_SUCCESS;
	::SetLastError(ERROR_SUCCESS);
}

void cIPC::SendBuffer ( LPCVOID Buffer, DWORD dwOffset, DWORD Size )
{
	if ( !Buffer || Size == 0 || !m_lpMem || !m_hDataMutex )
	{
		::SetLastError(ERROR_INVALID_HANDLE);
		return;
	}

	// Strict mathematical bounds checking with 64-bit overflow prevention
	const uint64_t reqEnd = static_cast<uint64_t>(dwOffset) + static_cast<uint64_t>(Size);
	if ( m_nSize == 0 || reqEnd > static_cast<uint64_t>(m_nSize) )
	{
		char szDiag[256];
		snprintf(szDiag, sizeof(szDiag), "[Enhancements IPC] SendBuffer out of bounds in '%s': offset=%lu, size=%lu, capacity=%lu\n",
			m_szFileMapName, dwOffset, Size, m_nSize);
		OutputDebugStringA(szDiag);
		::SetLastError(ERROR_BUFFER_OVERFLOW);
		return;
	}

	DWORD dwWait = WaitForSingleObject ( m_hDataMutex, 1000 );
	if ( dwWait != WAIT_OBJECT_0 && dwWait != WAIT_ABANDONED )
	{
		LastError = (dwWait == WAIT_TIMEOUT) ? WAIT_TIMEOUT : ::GetLastError();
		::SetLastError(LastError);
		char szDiag[256];
		snprintf(szDiag, sizeof(szDiag), "[Enhancements IPC] Mutex wait failed (0x%lx, err=%lu) on SendBuffer for '%s'\n",
			dwWait, LastError, m_szMutexName);
		OutputDebugStringA(szDiag);
		if (IsDebuggerPresent() || getenv("DBP_TRACE_ERROR"))
		{
			fputs(szDiag, stderr);
			fflush(stderr);
		}
		return;
	}

	// Modern C++20 span copy
	std::span<const std::byte> sourceSpan (
		reinterpret_cast<const std::byte*>(Buffer),
		Size
	);
	std::span<std::byte> destSpan (
		reinterpret_cast<std::byte*>(m_lpMem) + dwOffset,
		Size
	);
	std::ranges::copy(sourceSpan, destSpan.begin());

	ReleaseMutex ( m_hDataMutex );
	LastError = ERROR_SUCCESS;
	::SetLastError(ERROR_SUCCESS);
}
