#ifndef _DBOBLOCK_IO_H_
#define _DBOBLOCK_IO_H_

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <new>

namespace dbo_io
{
inline void LogIoFailure ( const char* pStage, const char* pFilename, DWORD dwError )
{
	char szMsg[512];
	std::snprintf ( szMsg, sizeof ( szMsg ), "[DBOBlockIO] %s failed for '%s' (win32=%lu)\n",
		pStage ? pStage : "io", pFilename ? pFilename : "<null>", static_cast<unsigned long>( dwError ) );
	OutputDebugStringA ( szMsg );
}

inline bool LoadBlockFile ( const char* pFilename, DWORD_PTR* ppBlock, DWORD* pdwSize )
{
	if ( ppBlock ) *ppBlock = 0;
	if ( pdwSize ) *pdwSize = 0;

	if ( !pFilename || !pFilename[0] || !ppBlock || !pdwSize )
	{
		LogIoFailure ( "LoadBlockFile(invalid-arg)", pFilename, ERROR_INVALID_PARAMETER );
		return false;
	}

	HANDLE hFile = CreateFileA ( pFilename, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL );
	if ( hFile == INVALID_HANDLE_VALUE )
	{
		LogIoFailure ( "LoadBlockFile(CreateFileA)", pFilename, GetLastError ( ) );
		return false;
	}

	SetLastError ( NO_ERROR );
	DWORD dwSizeHigh = 0;
	DWORD dwSize = GetFileSize ( hFile, &dwSizeHigh );
	DWORD dwSizeErr = GetLastError ( );
	if ( dwSize == INVALID_FILE_SIZE && dwSizeErr != NO_ERROR )
	{
		LogIoFailure ( "LoadBlockFile(GetFileSize)", pFilename, dwSizeErr );
		CloseHandle ( hFile );
		return false;
	}
	if ( dwSizeHigh != 0 || dwSize == 0 )
	{
		LogIoFailure ( "LoadBlockFile(bad-size)", pFilename, dwSize == 0 ? ERROR_FILE_INVALID : ERROR_FILE_TOO_LARGE );
		CloseHandle ( hFile );
		return false;
	}

	char* pBuffer = new ( std::nothrow ) char[dwSize];
	if ( !pBuffer )
	{
		LogIoFailure ( "LoadBlockFile(alloc)", pFilename, ERROR_NOT_ENOUGH_MEMORY );
		CloseHandle ( hFile );
		return false;
	}

	DWORD dwTotalRead = 0;
	while ( dwTotalRead < dwSize )
	{
		DWORD dwBytesRead = 0;
		if ( !ReadFile ( hFile, pBuffer + dwTotalRead, dwSize - dwTotalRead, &dwBytesRead, NULL ) )
		{
			LogIoFailure ( "LoadBlockFile(ReadFile)", pFilename, GetLastError ( ) );
			delete[] pBuffer;
			CloseHandle ( hFile );
			return false;
		}
		if ( dwBytesRead == 0 )
		{
			LogIoFailure ( "LoadBlockFile(short-read)", pFilename, ERROR_HANDLE_EOF );
			delete[] pBuffer;
			CloseHandle ( hFile );
			return false;
		}
		dwTotalRead += dwBytesRead;
	}

	CloseHandle ( hFile );
	*ppBlock = reinterpret_cast<DWORD_PTR>( pBuffer );
	*pdwSize = dwSize;
	return true;
}

inline bool SaveBlockFile ( const char* pFilename, DWORD_PTR pBlock, DWORD dwSize )
{
	if ( !pFilename || !pFilename[0] || pBlock == 0 || dwSize == 0 )
	{
		LogIoFailure ( "SaveBlockFile(invalid-arg)", pFilename, ERROR_INVALID_PARAMETER );
		return false;
	}

	if ( !DeleteFileA ( pFilename ) )
	{
		DWORD dwDelErr = GetLastError ( );
		if ( dwDelErr != ERROR_FILE_NOT_FOUND )
		{
			LogIoFailure ( "SaveBlockFile(DeleteFileA)", pFilename, dwDelErr );
			return false;
		}
	}

	HANDLE hFile = CreateFileA ( pFilename, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
	if ( hFile == INVALID_HANDLE_VALUE )
	{
		LogIoFailure ( "SaveBlockFile(CreateFileA)", pFilename, GetLastError ( ) );
		return false;
	}

	const char* pData = reinterpret_cast<const char*>( pBlock );
	DWORD dwTotalWritten = 0;
	while ( dwTotalWritten < dwSize )
	{
		DWORD dwBytesWritten = 0;
		if ( !WriteFile ( hFile, pData + dwTotalWritten, dwSize - dwTotalWritten, &dwBytesWritten, NULL ) )
		{
			DWORD dwWriteErr = GetLastError ( );
			LogIoFailure ( "SaveBlockFile(WriteFile)", pFilename, dwWriteErr );
			CloseHandle ( hFile );
			DeleteFileA ( pFilename );
			return false;
		}
		if ( dwBytesWritten == 0 )
		{
			LogIoFailure ( "SaveBlockFile(short-write)", pFilename, ERROR_WRITE_FAULT );
			CloseHandle ( hFile );
			DeleteFileA ( pFilename );
			return false;
		}
		dwTotalWritten += dwBytesWritten;
	}

	if ( !CloseHandle ( hFile ) )
	{
		LogIoFailure ( "SaveBlockFile(CloseHandle)", pFilename, GetLastError ( ) );
		return false;
	}

	return true;
}
} // namespace dbo_io

#endif // _DBOBLOCK_IO_H_
