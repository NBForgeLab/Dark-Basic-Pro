#if defined(__has_include)
#if __has_include("..\..\..\..\GameGuru\Include\preprocessor-flags.h")
#include "..\..\..\..\GameGuru\Include\preprocessor-flags.h"
#endif
#endif

#include "core.h"
#include <vector>
#include <string>
#include <string_view>
#include <cstdint>
#include <cstring>
#include "ipc.h"

#ifdef ENABLEIMGUI
#include "..\..\..\..\GameGuru\Imgui\imgui.h"
#include "..\..\..\..\GameGuru\Imgui\imgui_impl_win32.h"
#include "..\..\..\..\GameGuru\Imgui\imgui_gg_dx11.h"
#endif

#include "CInputC.h"

struct sFileMap
{
	cIPC*  pIPC = nullptr;
	char   szName [ 256 ] = {};

	sFileMap ( ) = default;
};

sFileMap g_FileMap [ 256 ];

#define FILEMAP_ID_DWORD		0
#define FILEMAP_ID_STRING		1
#define FILEMAP_ID_FLOAT		2

////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////

#undef DARKSDK
#define DARKSDK __declspec(dllexport)

DARKSDK void  CreateFileMap    ( int iID, DWORD_PTR dwName, DWORD dwSize );
DARKSDK void  OpenFileMap      ( int iID, DWORD_PTR dwName );
DARKSDK void  CloseFileMap     ( int iID );
DARKSDK void  DestroyFileMap   ( int iID );

DARKSDK DWORD GetFileMapDWORD  ( int iID, DWORD dwOffset );
DARKSDK DWORD_PTR GetFileMapString ( DWORD_PTR dwDestStr, int iID, DWORD dwOffset );
DARKSDK DWORD GetFileMapFloat  ( int iID, DWORD dwOffset );

DARKSDK void  SetFileMapDWORD  ( int iID, DWORD dwOffset, DWORD dwValue  );
DARKSDK void  SetFileMapString ( int iID, DWORD dwOffset, DWORD_PTR dwString );
DARKSDK void  SetFileMapFloat  ( int iID, DWORD dwOffset, float fValue );

DARKSDK void  SetEventAndWait  ( int iID );

bool CheckFileMapID ( int iID )
{
	if ( iID < 0 || iID >= 256 )
	{
		Error ( 7 );
		return false;
	}

	return true;
}

DARKSDK void CreateFileMap ( int iID, DWORD_PTR dwName, DWORD dwSize )
{
	if ( !CheckFileMapID ( iID ) )
		return;

	if ( dwSize == 0 || !IsReadablePointer(dwName) )
		return;

	char szSafeName[256];
	SafeStrCopy(szSafeName, dwName, sizeof(szSafeName));
	if ( szSafeName[0] == '\0' )
		return;

	SAFE_DELETE ( g_FileMap [ iID ].pIPC );
	g_FileMap [ iID ].szName[0] = '\0';

	cIPC* pIPC = new cIPC ( szSafeName, dwSize );
	if ( !pIPC->IsValid() )
	{
		delete pIPC;
		return;
	}

	g_FileMap [ iID ].pIPC = pIPC;
	strcpy_s ( g_FileMap [ iID ].szName, sizeof(g_FileMap [ iID ].szName), szSafeName );
}

DARKSDK void OpenFileMap ( int iID, DWORD_PTR dwName )
{
	if ( !CheckFileMapID ( iID ) )
		return;

	if ( !IsReadablePointer(dwName) )
		return;

	char szSafeName[256];
	SafeStrCopy(szSafeName, dwName, sizeof(szSafeName));
	if ( szSafeName[0] == '\0' )
		return;

	if ( g_FileMap [ iID ].pIPC == nullptr || strcmp ( g_FileMap [ iID ].szName, szSafeName ) != 0 )
	{
		SAFE_DELETE ( g_FileMap [ iID ].pIPC );
		g_FileMap [ iID ].szName[0] = '\0';

		cIPC* pIPC = new cIPC ( szSafeName, 0 );
		if ( !pIPC->IsValid() )
		{
			delete pIPC;
			return;
		}

		g_FileMap [ iID ].pIPC = pIPC;
		strcpy_s ( g_FileMap [ iID ].szName, sizeof(g_FileMap [ iID ].szName), szSafeName );
	}
}

DARKSDK void CloseFileMap ( int /*iID*/ )
{
	return;
}

DARKSDK void DestroyFileMap ( int iID )
{
	if ( !CheckFileMapID ( iID ) )
		return;

	SAFE_DELETE ( g_FileMap [ iID ].pIPC );
	g_FileMap [ iID ].szName[0] = '\0';
}

DARKSDK DWORD GetFileMapDWORD ( int iID, DWORD dwOffset )
{
	if ( !CheckFileMapID(iID) || !g_FileMap [ iID ].pIPC )
		return 0;

	DWORD dwValue = 0;
	g_FileMap [ iID ].pIPC->ReceiveBuffer ( &dwValue, dwOffset, sizeof ( dwValue ) );
	if ( ::GetLastError() == WAIT_TIMEOUT )
		Error ( 13 );
	return dwValue;
}

DARKSDK DWORD_PTR GetFileMapString ( DWORD_PTR dwDestStr, int iID, DWORD dwOffset )
{
	if ( dwDestStr && g_pGlob && g_pGlob->CreateDeleteString )
	{
		g_pGlob->CreateDeleteString ( (DWORD_PTR*)&dwDestStr, 0 );
	}

	if ( !CheckFileMapID(iID) || !g_FileMap [ iID ].pIPC )
		return 0;

	const DWORD capacity = g_FileMap [ iID ].pIPC->GetSize();
	if ( dwOffset >= capacity )
		return reinterpret_cast<DWORD_PTR>( SetupString ( "" ) );

	const size_t avail = static_cast<size_t>( capacity - dwOffset );
	const DWORD readLen = static_cast<DWORD>( (avail < 255) ? avail : 255 );

	char szString [ 256 ] = {};
	g_FileMap [ iID ].pIPC->ReceiveBuffer ( szString, dwOffset, readLen );
	if ( ::GetLastError() == WAIT_TIMEOUT )
		Error ( 13 );
	szString [ readLen ] = '\0';

	char* pReturnString = SetupString ( szString );
	return reinterpret_cast<DWORD_PTR>(pReturnString);
}

DARKSDK DWORD GetFileMapFloat ( int iID, DWORD dwOffset )
{
	if ( !CheckFileMapID(iID) || !g_FileMap [ iID ].pIPC )
		return 0;

	float fValue = 0.0f;
	g_FileMap [ iID ].pIPC->ReceiveBuffer ( &fValue, dwOffset, sizeof ( fValue ) );
	if ( ::GetLastError() == WAIT_TIMEOUT )
		Error ( 13 );
	DWORD dwResult = 0;
	memcpy ( &dwResult, &fValue, sizeof(dwResult) );
	return dwResult;
}

DARKSDK void SetFileMapDWORD ( int iID, DWORD dwOffset, DWORD dwValue )
{
	if ( !CheckFileMapID(iID) || !g_FileMap [ iID ].pIPC )
		return;

	g_FileMap [ iID ].pIPC->SendBuffer ( &dwValue, dwOffset, sizeof ( dwValue ) );
	if ( ::GetLastError() == WAIT_TIMEOUT )
		Error ( 13 );
}

DARKSDK void SetFileMapString ( int iID, DWORD dwOffset, DWORD_PTR dwString )
{
	if ( !CheckFileMapID(iID) || !g_FileMap [ iID ].pIPC )
		return;

	if ( !IsReadablePointer(dwString) )
		return;

	const DWORD capacity = g_FileMap [ iID ].pIPC->GetSize();
	if ( dwOffset >= capacity )
		return;

	const size_t avail = static_cast<size_t>( capacity - dwOffset );
	const size_t slotSize = (avail < 256) ? avail : 256;
	const size_t maxChars = slotSize - 1;

	char szSlot [ 256 ] = {};
	const size_t stringLen = SafeStrLen(dwString);
	const size_t copyLen = (stringLen < maxChars) ? stringLen : maxChars;
	if ( copyLen > 0 )
	{
		memcpy ( szSlot, reinterpret_cast<const char*>(dwString), copyLen );
	}
	szSlot [ copyLen ] = '\0';

	// Single atomic write: clears stale tail bytes, clamps to the 256-byte
	// string slot (max 255 chars + NUL), and preserves NUL termination even
	// near the end of the mapped buffer.
	g_FileMap [ iID ].pIPC->SendBuffer ( szSlot, dwOffset, static_cast<DWORD>(slotSize) );
	if ( ::GetLastError() == WAIT_TIMEOUT )
		Error ( 13 );
}

DARKSDK void SetFileMapFloat ( int iID, DWORD dwOffset, float fValue )
{
	if ( !CheckFileMapID(iID) || !g_FileMap [ iID ].pIPC )
		return;

	g_FileMap [ iID ].pIPC->SendBuffer ( &fValue, dwOffset, sizeof ( fValue ) );
	if ( ::GetLastError() == WAIT_TIMEOUT )
		Error ( 13 );
}

DARKSDK void SetEventAndWait ( int iID )
{
	if ( !CheckFileMapID(iID) || !g_FileMap [ iID ].pIPC )
		return;

	HANDLE hEvent = g_FileMap [ iID ].pIPC->m_hDataEvent;
	if ( !hEvent ) return;

	DWORD dwTimeOutDelay = 5000;
	ResetEvent ( hEvent );
	WaitForSingleObject ( hEvent, dwTimeOutDelay );
}
