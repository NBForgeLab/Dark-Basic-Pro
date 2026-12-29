
//////////////////////////////////////////////////////////////////////////////////
// INCLUDES / LIBS ///////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////


#include "csystemc.h"
#include ".\..\error\cerror.h"
#include ".\..\core\globstruct.h"

#include <windows.h>
#include <VersionHelpers.h>
#include <tchar.h>
#include <stdio.h>
#include <stdlib.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <climits>
#include <utility>
#include <commctrl.h>
#include <assert.h>
#pragma warning( push, 3 )
#pragma warning(disable:4786 4788)
#include <vector>
#pragma warning( pop )
using namespace std;
#include "dxdiaginfo.h"
#include "psapi.h"

// openGL headers for vid mem available command
//#include <GL/gl.h>
//#include <GL/glut.h> 
//#include <GL/glext.h>

#include "D3d9.h"
#include "DXGI.h"
#include <windows.h>
#include <winternl.h>
#include <tchar.h>
#include <stdio.h>
#include <d3dkmthk.h>
#pragma comment(lib, "gdi32.lib")  // Doesn't do much, since it doesn't have the exports anyway...


//////////////////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////




//////////////////////////////////////////////////////////////////////////////////
// GLOBALS ///////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

// DLL COntrol Structures
typedef DWORD (*MYPROC) (char*); 
DBPRO_GLOBAL HINSTANCE hDLLModule[256];

// Global Shared Data Pointer (passed in from core)
DBPRO_GLOBAL GlobStruct*				g_pGlob							= NULL;
DBPRO_GLOBAL PTR_FuncCreateStr		g_pCreateDeleteStringFunction	= NULL;

// setup typedefs to make function pointers readable
typedef IDirect3DDevice9*		( *GFX_GetDirect3DDevicePFN ) ( void );
GFX_GetDirect3DDevicePFN		g_GFX_GetDirect3DDevice;	// get pointer to D3D device
IDirect3DDevice9*				m_pD3D = NULL;

//////////////////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////




//////////////////////////////////////////////////////////////////////////////////
// INTERNAL FUNCTIONS ////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

DARKSDK void Constructor ( void )
{
	for(int dllid=0; dllid<=255; dllid++)
		hDLLModule[dllid]=NULL;
}

DARKSDK void Destructor ( void )
{
	// Free a DLLs
	for(int dllid=0; dllid<=255; dllid++)
	{
		if(hDLLModule[dllid])
		{
			FreeLibrary(hDLLModule[dllid]);
			hDLLModule[dllid]=NULL;
		}
	}
}

DARKSDK void SetErrorHandler ( LPVOID pErrorHandlerPtr )
{
	// Update error handler pointer
	g_pErrorHandler = (CRuntimeErrorHandler*)pErrorHandlerPtr;
}

DARKSDK void PassCoreData( LPVOID pGlobPtr )
{
	// Held in Core, used here..
	g_pGlob = (GlobStruct*)pGlobPtr;
	if (!g_pGlob)
	{
		g_pCreateDeleteStringFunction = nullptr;
		g_GFX_GetDirect3DDevice = nullptr;
		m_pD3D = nullptr;
		return;
	}
	g_pCreateDeleteStringFunction = g_pGlob->CreateDeleteString;

	// setup function pointers
	g_GFX_GetDirect3DDevice = g_pGlob->g_GFX
		? ( GFX_GetDirect3DDevicePFN ) GetProcAddress ( g_pGlob->g_GFX, "?GetDirect3DDevice@@YAPEAUIDirect3DDevice9@@XZ" )
		: nullptr;
	if(g_GFX_GetDirect3DDevice) m_pD3D = g_GFX_GetDirect3DDevice ( ); else m_pD3D=nullptr;
}

DARKSDK void RefreshD3D ( int iMode )
{
	// mike - 230406 - updated this function so D3D is reset

	// mike - 240604 - no need for this now

	/*
	if(iMode==0)
	{
		// Remove all traces of old D3D usage
		//Destructor();
	}
	if(iMode==1)
	{
		Constructor ( );
		PassCoreData ( g_pGlob );
	}
	*/
}

DARKSDK void* GetGlobalStructure ( void )
{
	// MIKE - 050104 - function to allow expansion packs to get the global structure
	return g_pGlob;
}

//
// Internal Commands
//

DARKSDK bool CallExist(HINSTANCE hDLLModule, char* DecoratedName)
{
	if(!hDLLModule || !DecoratedName)
		return false;
	FARPROC fpAddress = (FARPROC)GetProcAddress(hDLLModule, DecoratedName);
	if(fpAddress)
		return true;
	else
		return false;
}

namespace {

enum class DynArgKind : uint8_t { IntPtr = 0, Float32 = 1, Float64 = 2 };

template <DynArgKind K>
struct DynArgType { using type = uintptr_t; };

template <>
struct DynArgType<DynArgKind::Float32> { using type = float; };

template <>
struct DynArgType<DynArgKind::Float64> { using type = double; };

template <DynArgKind K>
typename DynArgType<K>::type UnpackDynArg(uintptr_t raw) noexcept
{
	if constexpr (K == DynArgKind::Float32)
	{
		float val = 0.0f;
		const uint32_t bits = static_cast<uint32_t>(raw);
		memcpy(&val, &bits, sizeof(val));
		return val;
	}
	else if constexpr (K == DynArgKind::Float64)
	{
		double val = 0.0;
		const uint64_t bits = static_cast<uint64_t>(raw);
		memcpy(&val, &bits, sizeof(val));
		return val;
	}
	else
	{
		return raw;
	}
}

template <DynArgKind K0, DynArgKind K1, DynArgKind K2, DynArgKind K3>
DWORD_PTR InvokeDynTyped(void* func, const uintptr_t* a, int argc)
{
	using T0 = typename DynArgType<K0>::type;
	using T1 = typename DynArgType<K1>::type;
	using T2 = typename DynArgType<K2>::type;
	using T3 = typename DynArgType<K3>::type;
	using U = uintptr_t;

	switch (argc)
	{
		case 0:  return reinterpret_cast<DWORD_PTR (*)()>(func)();
		case 1:  return reinterpret_cast<DWORD_PTR (*)(T0)>(func)(UnpackDynArg<K0>(a[0]));
		case 2:  return reinterpret_cast<DWORD_PTR (*)(T0,T1)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]));
		case 3:  return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]));
		case 4:  return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]));
		case 5:  return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4]);
		case 6:  return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5]);
		case 7:  return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6]);
		case 8:  return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7]);
		case 9:  return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8]);
		case 10: return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8], a[9]);
		case 11: return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8], a[9], a[10]);
		case 12: return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
		case 13: return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12]);
		case 14: return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
		case 15: return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U,U,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13], a[14]);
		case 16: return reinterpret_cast<DWORD_PTR (*)(T0,T1,T2,T3,U,U,U,U,U,U,U,U,U,U,U,U)>(func)(UnpackDynArg<K0>(a[0]), UnpackDynArg<K1>(a[1]), UnpackDynArg<K2>(a[2]), UnpackDynArg<K3>(a[3]), a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13], a[14], a[15]);
		default: return 0;
	}
}

using DynDispatchFn = DWORD_PTR (*)(void*, const uintptr_t*, int);

template <size_t Index>
constexpr DynDispatchFn MakeDynDispatchEntry() noexcept
{
	constexpr DynArgKind k0 = static_cast<DynArgKind>(Index % 3);
	constexpr DynArgKind k1 = static_cast<DynArgKind>((Index / 3) % 3);
	constexpr DynArgKind k2 = static_cast<DynArgKind>((Index / 9) % 3);
	constexpr DynArgKind k3 = static_cast<DynArgKind>((Index / 27) % 3);
	return &InvokeDynTyped<k0, k1, k2, k3>;
}

template <size_t... Is>
constexpr auto BuildDynDispatchTable(std::index_sequence<Is...>) noexcept
{
	return std::array<DynDispatchFn, sizeof...(Is)>{ MakeDynDispatchEntry<Is>()... };
}

constexpr auto kDynDispatchTable = BuildDynDispatchTable(std::make_index_sequence<81>{});

constexpr uint8_t SlotKind(uint32_t floatMask, uint32_t doubleMask, uint32_t bit) noexcept
{
	if (doubleMask & (1u << bit)) return static_cast<uint8_t>(DynArgKind::Float64);
	if (floatMask & (1u << bit)) return static_cast<uint8_t>(DynArgKind::Float32);
	return static_cast<uint8_t>(DynArgKind::IntPtr);
}

} // namespace

extern "C" DARKSDK DWORD_PTR __cdecl asm_dynamic_call_typed(void* func, const uintptr_t* args, int argc, uint32_t floatMask, uint32_t doubleMask)
{
	if (!func || argc < 0 || argc > 16 || (argc > 0 && !args))
		return 0;

	uintptr_t a[16] = {};
	for (int i = 0; i < argc; ++i)
		a[i] = args[i];

	const size_t k0 = SlotKind(floatMask, doubleMask, 0);
	const size_t k1 = SlotKind(floatMask, doubleMask, 1);
	const size_t k2 = SlotKind(floatMask, doubleMask, 2);
	const size_t k3 = SlotKind(floatMask, doubleMask, 3);
	const size_t tableIdx = k0 + k1 * 3 + k2 * 9 + k3 * 27;
	return kDynDispatchTable[tableIdx](func, a, argc);
}

extern "C" DARKSDK DWORD_PTR __cdecl asm_dynamic_call(void* func, const uintptr_t* args, int argc)
{
	return asm_dynamic_call_typed(func, args, argc, 0u, 0u);
}

DARKSDK bool Call64(HINSTANCE hModule, char* DecoratedName, const uintptr_t* pDataAddress, int paramnum, DWORD_PTR* ReturnData)
{
	if (!hModule || !DecoratedName || paramnum < 0 || paramnum > 16 || (paramnum > 0 && !pDataAddress))
		return false;

	FARPROC fpAddress = GetProcAddress(hModule, DecoratedName);
	if (!fpAddress)
		return false;

	DWORD_PTR res = asm_dynamic_call(reinterpret_cast<void*>(fpAddress), pDataAddress, paramnum);
	if (ReturnData)
		*ReturnData = res;
	return true;
}

DARKSDK bool Call(HINSTANCE hModule, char* DecoratedName, DWORD* pDataAddress, int paramnum, DWORD_PTR* ReturnData)
{
	if (paramnum < 0 || paramnum > 16 || (paramnum > 0 && !pDataAddress))
		return false;

	uintptr_t args64[16] = {};
	for (int i = 0; i < paramnum; ++i)
		args64[i] = static_cast<uintptr_t>(pDataAddress[i]);

	return Call64(hModule, DecoratedName, args64, paramnum, ReturnData);
}

DARKSDK DWORD_PTR CallDLL_Param64( int dllid, LPSTR pDLLFunction, int paramnum, const uintptr_t* pDataAddress )
{
	if (paramnum < 0 || paramnum > 16 || (paramnum > 0 && !pDataAddress))
	{
		RunTimeError(RUNTIMEERROR_SYSDLLCALLFAILED);
		return 0;
	}
	DWORD_PTR ReturnData=0;
	if(dllid>=1 && dllid<=255)
	{
		if(hDLLModule[dllid])
		{
			if(!Call64(hDLLModule[dllid], pDLLFunction, pDataAddress, paramnum, &ReturnData))
			{
				RunTimeError(RUNTIMEERROR_SYSDLLCALLFAILED);
			}
		}
		else
			RunTimeError(RUNTIMEERROR_SYSDLLNOTEXIST);
	}
	else
		RunTimeError(RUNTIMEERROR_SYSDLLINDEXINVALID);

	return ReturnData;
}

DARKSDK DWORD_PTR CallDLL_Param( int dllid, LPSTR pDLLFunction, int paramnum, DWORD* pDataAddress )
{
	if (paramnum < 0 || paramnum > 16 || (paramnum > 0 && !pDataAddress))
	{
		RunTimeError(RUNTIMEERROR_SYSDLLCALLFAILED);
		return 0;
	}
	uintptr_t args64[16] = {};
	for (int i = 0; i < paramnum; ++i)
		args64[i] = static_cast<uintptr_t>(pDataAddress[i]);
	return CallDLL_Param64(dllid, pDLLFunction, paramnum, args64);
}

//
// Commands
//

// System Expressions

DARKSDK int TMEMAvailable(void)
{
	MEMORYSTATUSEX memoryStatus{};
	memoryStatus.dwLength = sizeof ( MEMORYSTATUSEX );
	if ( ::GlobalMemoryStatusEx ( &memoryStatus ) )
	{
		DWORDLONG totalMB = ( memoryStatus.ullTotalPhys + ( 1024 * 1024 - 1 ) ) / ( 1024 * 1024 );
		if ( totalMB > static_cast<DWORDLONG>( INT_MAX ) )
			return INT_MAX;
		return static_cast<int>( totalMB );
	}
	return 0;
}

// Define a function pointer to the Direct3DCreate9Ex function.
typedef HRESULT (WINAPI *LPDIRECT3DCREATE9EX)( UINT, void **);
HMODULE g_libHandle = NULL;
LPDIRECT3DCREATE9EX g_Direct3DCreate9ExPtr = NULL;

void FreeD3D9Ex ( void )
{
    // Free the library.
	if ( g_libHandle )
	{
	    FreeLibrary( g_libHandle );
		g_libHandle = NULL;
	}
}

HRESULT CheckD3D9Ex( void )
{
    HRESULT hr = E_FAIL;

    // Manually load the d3d9.dll library.
    g_libHandle = LoadLibraryEx("d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(g_libHandle != NULL)
    {
        // Obtain the address of the Direct3DCreate9Ex function. 
        g_Direct3DCreate9ExPtr = (LPDIRECT3DCREATE9EX)GetProcAddress( g_libHandle, "Direct3DCreate9Ex" );
        if ( g_Direct3DCreate9ExPtr != NULL)
        {
            // Direct3DCreate9Ex is supported.
            hr = S_OK;
        }
        else
        {
            // Direct3DCreate9Ex is not supported on this
            // operating system.
            hr = ERROR_NOT_SUPPORTED;
			FreeD3D9Ex();
        }
    }
    return hr;
}

DARKSDK int DMEMAvailable(void)
{
	static int Memory = 0;
	HANDLE ProcessHandle = GetCurrentProcess();
	LONGLONG dedicatedBytesUsed = 0;
	LONGLONG sharedBytesUsed = 0;
	LONGLONG committedBytesUsed = 0;
	HMODULE gdi32Handle = LoadLibraryEx(TEXT("gdi32.dll"), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	PFND3DKMT_QUERYSTATISTICS queryD3DKMTStatistics = nullptr;
	if (gdi32Handle)
		queryD3DKMTStatistics = (PFND3DKMT_QUERYSTATISTICS)GetProcAddress(gdi32Handle, "D3DKMTQueryStatistics");
        
	if (queryD3DKMTStatistics && CheckD3D9Ex()==S_OK )
	{
		D3DKMT_QUERYSTATISTICS queryStatistics;
		IDirect3D9Ex* pDX = NULL;
		//Direct3DCreate9Ex ( D3D_SDK_VERSION, &pDX ); // 221214 - not supported in XP
		g_Direct3DCreate9ExPtr ( D3D_SDK_VERSION, (void**)&pDX );
		if ( pDX ) 
		{
			memset(&queryStatistics, 0, sizeof(D3DKMT_QUERYSTATISTICS));
			queryStatistics.Type = D3DKMT_QUERYSTATISTICS_PROCESS;
			pDX->GetAdapterLUID(0,&queryStatistics.AdapterLuid);
			queryStatistics.hProcess = ProcessHandle;
			if (queryD3DKMTStatistics(&queryStatistics)==0) 
			{
				committedBytesUsed = queryStatistics.QueryResult.ProcessInformation.SystemMemory.BytesAllocated;
			}
			memset(&queryStatistics, 0, sizeof(D3DKMT_QUERYSTATISTICS));
			queryStatistics.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
			pDX->GetAdapterLUID(0,&queryStatistics.AdapterLuid);
			if (queryD3DKMTStatistics(&queryStatistics)==0) 
			{
				ULONG i;
				ULONG segmentCount = queryStatistics.QueryResult.AdapterInformation.NbSegments;
				for (i = 0; i < segmentCount; i++) 
				{
					memset(&queryStatistics, 0, sizeof(D3DKMT_QUERYSTATISTICS));
					queryStatistics.Type = D3DKMT_QUERYSTATISTICS_SEGMENT;
					pDX->GetAdapterLUID(0,&queryStatistics.AdapterLuid);
					queryStatistics.QuerySegment.SegmentId = i;
					if (queryD3DKMTStatistics(&queryStatistics)==0) 
					{
						// Aperture check
						bool aperture = (queryStatistics.QueryResult.SegmentInformation.Aperture != 0);
                    
						memset(&queryStatistics, 0, sizeof(D3DKMT_QUERYSTATISTICS));
						queryStatistics.Type = D3DKMT_QUERYSTATISTICS_PROCESS_SEGMENT;
						pDX->GetAdapterLUID(0,&queryStatistics.AdapterLuid);
						queryStatistics.hProcess = ProcessHandle;
						queryStatistics.QueryProcessSegment.SegmentId = i;
						if (queryD3DKMTStatistics(&queryStatistics)==0)
						{
							if (aperture)
								sharedBytesUsed += queryStatistics.QueryResult
																	.ProcessSegmentInformation
																	.BytesCommitted;
							else
								dedicatedBytesUsed += queryStatistics.QueryResult
																		.ProcessSegmentInformation
																		.BytesCommitted;
						}
					}
				}
			}

			// free DX9Ex when done
			pDX->Release();
		}
	}
	FreeD3D9Ex();
        
	// free GDI DLL
	if ( gdi32Handle )
	{
		FreeLibrary(gdi32Handle);
		gdi32Handle = nullptr;
	}

	// Pass dedicated memory used back to DBP
	Memory = static_cast<int>(dedicatedBytesUsed / 1024 / 1024);
	return Memory;
}

DARKSDK int SMEMAvailable(void)
{
	MEMORYSTATUSEX memoryStatus{};
	memoryStatus.dwLength = sizeof ( MEMORYSTATUSEX );
	if ( ::GlobalMemoryStatusEx ( &memoryStatus ) )
	{
		DWORDLONG availMB = ( memoryStatus.ullAvailPhys + ( 1024 * 1024 - 1 ) ) / ( 1024 * 1024 );
		if ( availMB > static_cast<DWORDLONG>( INT_MAX ) )
			return INT_MAX;
		return static_cast<int>( availMB );
	}
	return 0;
}

DARKSDK int SMEMAvailable( int iMode )
{
	if ( iMode == 2 )
	{
		// U75 - 050510 - returns Virtual Size in KB
		MEMORYSTATUSEX statex{};
		statex.dwLength = sizeof (statex);
		if ( GlobalMemoryStatusEx (&statex) )
		{
			DWORDLONG dwVMUsed = ( statex.ullTotalVirtual > statex.ullAvailVirtual )
				? ( ( statex.ullTotalVirtual - statex.ullAvailVirtual ) / 1024 )
				: 0;
			if ( dwVMUsed > static_cast<DWORDLONG>( INT_MAX ) )
				return INT_MAX;
			return static_cast<int>( dwVMUsed );
		}
		return 0;
	}
	else
	{
		PROCESS_MEMORY_COUNTERS pmc{};
		pmc.cb = sizeof ( PROCESS_MEMORY_COUNTERS );
		if ( GetProcessMemoryInfo ( GetCurrentProcess(), &pmc, sizeof(pmc) ) )
		{
			SIZE_T usageKB = pmc.PagefileUsage / 1024;
			if ( usageKB > static_cast<SIZE_T>( INT_MAX ) )
				return INT_MAX;
			return static_cast<int>( usageKB );
		}
		return 0;
	}
}

// global activity

DARKSDK void DisableEscapeKey(void)
{
	g_pGlob->bEscapeKeyEnabled=false;
}

DARKSDK void EnableEscapeKey(void)
{
	g_pGlob->bEscapeKeyEnabled=true;
}

DARKSDK void DisableSystemKeys(void)
{
	UINT nPreviousState;
	SystemParametersInfo (SPI_SETSCREENSAVERRUNNING, TRUE, &nPreviousState, 0);
	g_pGlob->bSystemKeyEnabled=false;
}

DARKSDK void EnableSystemKeys(void)
{
	UINT nPreviousState;
	SystemParametersInfo (SPI_SETSCREENSAVERRUNNING, FALSE, &nPreviousState, 0); 
	g_pGlob->bSystemKeyEnabled=true;
}

static inline LPSTR AllocCopyCString(DWORD_PTR existingPtr, const char* src)
{
	if (!g_pCreateDeleteStringFunction)
		return nullptr;
	if (!src)
	{
		if (existingPtr)
			g_pCreateDeleteStringFunction(&existingPtr, 0);
		return nullptr;
	}
	const size_t len = strlen(src);
	if (len >= static_cast<size_t>(MAXDWORD))
	{
		if (existingPtr)
			g_pCreateDeleteStringFunction(&existingPtr, 0);
		return nullptr;
	}
	// Allocate into a fresh slot and copy before freeing existingPtr so real
	// CreateSingleString (which does not free on dwSize > 0) never leaks and
	// inputs aliasing existingPtr remain valid during the copy.
	DWORD_PTR newSlot = 0;
	g_pCreateDeleteStringFunction(&newSlot, static_cast<DWORD>(len + 1));
	if (!newSlot)
	{
		if (existingPtr)
			g_pCreateDeleteStringFunction(&existingPtr, 0);
		return nullptr;
	}
	LPSTR dest = reinterpret_cast<LPSTR>(newSlot);
	if (len > 0)
		memcpy(dest, src, len);
	dest[len] = '\0';
	if (existingPtr)
		g_pCreateDeleteStringFunction(&existingPtr, 0);
	return dest;
}

DARKSDK void ExitPrompt(DWORD_PTR pString, DWORD_PTR pString2)
{
	if(!g_pGlob || !g_pCreateDeleteStringFunction)
		return;
	if(pString)
	{
		g_pGlob->pExitPromptString = AllocCopyCString(
			reinterpret_cast<DWORD_PTR>(g_pGlob->pExitPromptString),
			reinterpret_cast<const char*>(pString));
	}
	if(pString2)
	{
		g_pGlob->pExitPromptString2 = AllocCopyCString(
			reinterpret_cast<DWORD_PTR>(g_pGlob->pExitPromptString2),
			reinterpret_cast<const char*>(pString2));
	}
}

// checklist commands

DARKSDK void EmptyChecklist( void )
{
	if(!g_pGlob)
		return;
	g_pGlob->checklistexists = false;
	g_pGlob->checklisthasvalues = false;
	g_pGlob->checklisthasstrings = false;
	g_pGlob->checklistqty = 0;
	if(!g_pGlob->checklist)
		return;
	for(DWORD ci=0; ci<g_pGlob->dwChecklistArraySize; ci++)
	{
		g_pGlob->checklist[ci].valuea=-1;
		g_pGlob->checklist[ci].valueb=-1;
		g_pGlob->checklist[ci].valuec=-1;
		g_pGlob->checklist[ci].valued=-1;
		if(g_pGlob->checklist[ci].string && g_pGlob->checklist[ci].dwStringSize > 0)
			g_pGlob->checklist[ci].string[0] = '\0';
	}
}

DARKSDK int ChecklistQuantity( void )
{
	return g_pGlob->checklistqty;
}

DARKSDK bool CheckListForValue ( int iIndex )
{
	if(g_pGlob->checklistexists==false)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTNOTEXIST);
		return false;
	}
	if(iIndex<1 || iIndex>(int)g_pGlob->dwChecklistArraySize)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTILLEGALNUMBER);
		return false;
	}
	if(g_pGlob->checklisthasvalues==false)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTONLYSTRINGS);
		return false;
	}
	if(iIndex>g_pGlob->checklistqty)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTNUMBERWRONG);
		return false;
	}
	return true;
}

DARKSDK int ChecklistValueA( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return g_pGlob->checklist[iIndex-1].valuea;
}

DARKSDK int ChecklistValueB( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return g_pGlob->checklist[iIndex-1].valueb;
}

DARKSDK int ChecklistValueC( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return g_pGlob->checklist[iIndex-1].valuec;
}

DARKSDK int ChecklistValueD( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return g_pGlob->checklist[iIndex-1].valued;
}

DARKSDK DWORD ChecklistFValueA ( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return *(DWORD*)&g_pGlob->checklist[iIndex-1].fvaluea;
}

DARKSDK DWORD ChecklistFValueB ( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return *(DWORD*)&g_pGlob->checklist[iIndex-1].fvalueb;
}

DARKSDK DWORD ChecklistFValueC ( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return *(DWORD*)&g_pGlob->checklist[iIndex-1].fvaluec;
}

DARKSDK DWORD ChecklistFValueD ( int iIndex )
{
	if ( !CheckListForValue ( iIndex ) ) return 0;
	return *(DWORD*)&g_pGlob->checklist[iIndex-1].fvalued;
}

DARKSDK DWORD_PTR ChecklistString( DWORD_PTR pDestStr, int iIndex )
{
	if(g_pGlob->checklistexists==false)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTNOTEXIST);
		return NULL;
	}
	if(iIndex<1 || iIndex>(int)g_pGlob->dwChecklistArraySize)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTILLEGALNUMBER);
		return NULL;
	}
	if(g_pGlob->checklisthasstrings==false)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTONLYVALUES);
		return NULL;
	}
	if(iIndex>g_pGlob->checklistqty)
	{
		RunTimeError(RUNTIMEERROR_CHECKLISTNUMBERWRONG);
		return NULL;
	}

	// Free old string
	if(pDestStr && g_pCreateDeleteStringFunction) g_pCreateDeleteStringFunction((DWORD_PTR*)&pDestStr, 0);

	// Return string
	if(g_pGlob->checklist && g_pGlob->checklist[iIndex-1].string)
	{
		return reinterpret_cast<DWORD_PTR>(AllocCopyCString(0, g_pGlob->checklist[iIndex-1].string));
	}
	return NULL;
}

// DLL Commands

DARKSDK void DLLLoadCore( DWORD_PTR pDLLFile, int dllid )
{
	// Load a DLL (LOAD DLL)
	if(!pDLLFile)
	{
		RunTimeSoftWarning(RUNTIMEERROR_SYSCOULDNOTLOADDLL);
		return;
	}
	if(dllid>=1 && dllid<=255)
	{
		if(hDLLModule[dllid]==NULL)
		{
			hDLLModule[dllid] = LoadLibraryEx((LPSTR)pDLLFile, nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
			if(!hDLLModule[dllid])
			{
				RunTimeSoftWarning(RUNTIMEERROR_SYSCOULDNOTLOADDLL);
			}
		}
		else
			RunTimeError(RUNTIMEERROR_SYSDLLALREADYEXISTS);
	}
	else
		RunTimeError(RUNTIMEERROR_SYSDLLINDEXINVALID);
}

DARKSDK void DLLLoad( DWORD_PTR pDLLFile, int dllid )
{
	if(!pDLLFile)
	{
		RunTimeSoftWarning(RUNTIMEERROR_SYSCOULDNOTLOADDLL);
		return;
	}

	// Uses actual or virtual file..
	char VirtualFilename[_MAX_PATH] = {};
	const char* srcPath = reinterpret_cast<const char*>(pDLLFile);
	const size_t srcLen = strnlen(srcPath, _MAX_PATH);
	if(srcLen >= _MAX_PATH)
	{
		RunTimeSoftWarning(RUNTIMEERROR_SYSCOULDNOTLOADDLL);
		return;
	}
	memcpy(VirtualFilename, srcPath, srcLen);
	VirtualFilename[srcLen] = '\0';
	if(g_pGlob && g_pGlob->UpdateFilenameFromVirtualTable)
		g_pGlob->UpdateFilenameFromVirtualTable( VirtualFilename );

	// Decrypt and use media, re-encrypt
	if(g_pGlob && g_pGlob->Decrypt)
		g_pGlob->Decrypt( VirtualFilename );
	DLLLoadCore( reinterpret_cast<DWORD_PTR>(VirtualFilename), dllid );
	if(g_pGlob && g_pGlob->Encrypt)
		g_pGlob->Encrypt( VirtualFilename );
}

DARKSDK void DLLDelete( int dllid )
{
	// Free a DLL (DELETE DLL)
	if(dllid>=1 && dllid<=255)
	{
		if(hDLLModule[dllid])
		{
			FreeLibrary(hDLLModule[dllid]);
			hDLLModule[dllid]=NULL;
		}
		else
			RunTimeError(RUNTIMEERROR_SYSDLLNOTEXIST);
	}
	else
		RunTimeError(RUNTIMEERROR_SYSDLLINDEXINVALID);
}

DARKSDK int DLLExist( int dllid )
{
	int iRes=0;
	if(dllid>=1 && dllid<=255)
	{
		if(hDLLModule[dllid]) iRes=1;
	}
	else
		RunTimeError(RUNTIMEERROR_SYSDLLINDEXINVALID);

	return iRes;
}

DARKSDK int DLLCallExist( int dllid, DWORD_PTR pDLLFunction )
{
	int iRes=0;
	if(dllid>=1 && dllid<=255)
	{
		if(hDLLModule[dllid])
		{
			// Call DLL-Function (CALL DLL)
			if(CallExist(hDLLModule[dllid], (LPSTR)pDLLFunction)) iRes=1;
		}
	}
	else
		RunTimeError(RUNTIMEERROR_SYSDLLINDEXINVALID);

	return iRes;
}

DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction )
{
	DWORD Data[1]; Data[0]=0;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 0, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1 )
{
	DWORD Data[2]; Data[0]=P1;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 1, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2 )
{
	DWORD Data[3]; Data[0]=P1; Data[1]=P2;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 2, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3 )
{
	DWORD Data[4]; Data[0]=P1; Data[1]=P2; Data[2]=P3;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 3, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4 )
{
	DWORD Data[5]; Data[0]=P1; Data[1]=P2; Data[2]=P3; Data[3]=P4;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 4, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5 )
{
	DWORD Data[6]; Data[0]=P1; Data[1]=P2; Data[2]=P3; Data[3]=P4; Data[4]=P5;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 5, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6 )
{
	DWORD Data[7]; Data[0]=P1; Data[1]=P2; Data[2]=P3; Data[3]=P4; Data[4]=P5; Data[5]=P6;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 6, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7 )
{
	DWORD Data[8]; Data[0]=P1; Data[1]=P2; Data[2]=P3; Data[3]=P4; Data[4]=P5; Data[5]=P6; Data[6]=P7;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 7, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8 )
{
	DWORD Data[9]; Data[0]=P1; Data[1]=P2; Data[2]=P3; Data[3]=P4; Data[4]=P5; Data[5]=P6; Data[6]=P7; Data[7]=P8;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 8, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8,DWORD P9 )
{
	DWORD Data[10]; Data[0]=P1; Data[1]=P2; Data[2]=P3; Data[3]=P4; Data[4]=P5; Data[5]=P6; Data[6]=P7; Data[7]=P8; Data[8]=P9;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 9, Data );
}
DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8,DWORD P9,DWORD P10 )
{
	DWORD Data[10]; Data[0]=P1; Data[1]=P2; Data[2]=P3; Data[3]=P4; Data[4]=P5; Data[5]=P6; Data[6]=P7; Data[7]=P8; Data[8]=P9; Data[9]=P10;
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, 10, Data );
}
DARKSDK DWORD_PTR CallDLLX( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR pDataPtr, DWORD dwNumberOfDWORDS )
{
	if (dwNumberOfDWORDS > 16u || (dwNumberOfDWORDS > 0u && !pDataPtr))
	{
		RunTimeError(RUNTIMEERROR_SYSDLLCALLFAILED);
		return 0;
	}
	return CallDLL_Param( dllid, (LPSTR)pDLLFunction, static_cast<int>(dwNumberOfDWORDS), reinterpret_cast<DWORD*>(pDataPtr) );
}

DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction )
{
	CallDLL( dllid, pDLLFunction );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1 )
{
	CallDLL( dllid, pDLLFunction, P1 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2 )
{
	CallDLL( dllid, pDLLFunction, P1,P2 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3,P4 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3,P4,P5 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3,P4,P5,P6 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3,P4,P5,P6,P7 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3,P4,P5,P6,P7,P8 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8,DWORD P9 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3,P4,P5,P6,P7,P8,P9 );
}
DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8,DWORD P9,DWORD P10 )
{
	CallDLL( dllid, pDLLFunction, P1,P2,P3,P4,P5,P6,P7,P8,P9,P10 );
}
DARKSDK void _CallDLLX( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR pDataPtr, DWORD dwNumberOfDWORDS )
{
	CallDLLX( dllid, pDLLFunction, pDataPtr, dwNumberOfDWORDS );
}

DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction )
{
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 0, nullptr );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1 )
{
	const uintptr_t Data[1] = { P1 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 1, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2 )
{
	const uintptr_t Data[2] = { P1, P2 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 2, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3 )
{
	const uintptr_t Data[3] = { P1, P2, P3 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 3, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4 )
{
	const uintptr_t Data[4] = { P1, P2, P3, P4 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 4, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5 )
{
	const uintptr_t Data[5] = { P1, P2, P3, P4, P5 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 5, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6 )
{
	const uintptr_t Data[6] = { P1, P2, P3, P4, P5, P6 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 6, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7 )
{
	const uintptr_t Data[7] = { P1, P2, P3, P4, P5, P6, P7 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 7, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7,DWORD_PTR P8 )
{
	const uintptr_t Data[8] = { P1, P2, P3, P4, P5, P6, P7, P8 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 8, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7,DWORD_PTR P8,DWORD_PTR P9 )
{
	const uintptr_t Data[9] = { P1, P2, P3, P4, P5, P6, P7, P8, P9 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 9, Data );
}
DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7,DWORD_PTR P8,DWORD_PTR P9,DWORD_PTR P10 )
{
	const uintptr_t Data[10] = { P1, P2, P3, P4, P5, P6, P7, P8, P9, P10 };
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, 10, Data );
}
DARKSDK DWORD_PTR CallDLLX64( int dllid, DWORD_PTR pDLLFunction, const uintptr_t* pDataPtr, DWORD dwNumberOfArgs )
{
	if (dwNumberOfArgs > 16u || (dwNumberOfArgs > 0u && !pDataPtr))
	{
		RunTimeError(RUNTIMEERROR_SYSDLLCALLFAILED);
		return 0;
	}
	return CallDLL_Param64( dllid, (LPSTR)pDLLFunction, static_cast<int>(dwNumberOfArgs), pDataPtr );
}

DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction ) { CallDLL64( dllid, pDLLFunction ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1 ) { CallDLL64( dllid, pDLLFunction, P1 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2 ) { CallDLL64( dllid, pDLLFunction, P1, P2 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3, P4 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3, P4, P5 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3, P4, P5, P6 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3, P4, P5, P6, P7 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7,DWORD_PTR P8 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3, P4, P5, P6, P7, P8 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7,DWORD_PTR P8,DWORD_PTR P9 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3, P4, P5, P6, P7, P8, P9 ); }
DARKSDK void _CallDLL64( int dllid, DWORD_PTR pDLLFunction, DWORD_PTR P1,DWORD_PTR P2,DWORD_PTR P3,DWORD_PTR P4,DWORD_PTR P5,DWORD_PTR P6,DWORD_PTR P7,DWORD_PTR P8,DWORD_PTR P9,DWORD_PTR P10 ) { CallDLL64( dllid, pDLLFunction, P1, P2, P3, P4, P5, P6, P7, P8, P9, P10 ); }
DARKSDK void _CallDLLX64( int dllid, DWORD_PTR pDLLFunction, const uintptr_t* pDataPtr, DWORD dwNumberOfArgs ) { CallDLLX64( dllid, pDLLFunction, pDataPtr, dwNumberOfArgs ); }

//////////////////////////////////////////////////////////////////////////////////
// DARK SDK SECTION //////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

#ifdef DARKSDK_COMPILE

void ConstructorSystem ( void )
{
	Constructor ( );
}

void DestructorSystem ( void )
{
	Destructor ( );
}

void SetErrorHandlerSystem ( LPVOID pErrorHandlerPtr )
{
	SetErrorHandler ( pErrorHandlerPtr );
}

void PassCoreDataSystem( LPVOID pGlobPtr )
{
	PassCoreData( pGlobPtr );
}

void RefreshD3DSystem ( int iMode )
{
	RefreshD3D ( iMode );
}

int dbSystemTMEMAvailable (void)
{
	return TMEMAvailable ( );
}

int dbSystemDMEMAvailable(void)
{
	return DMEMAvailable ( );
}

int dbSystemSMEMAvailable(void)
{
	return SMEMAvailable ( );
}

void dbDisableEscapeKey(void)
{
	DisableEscapeKey ( );
}

void dbEnableEscapeKey(void)
{
	EnableEscapeKey ( );
}

void dbDisableSystemKeys(void)
{
	DisableSystemKeys ( );
}

void dbEnableSystemKeys(void)
{
	EnableSystemKeys ( );
}

void dbExitPrompt(char* pString, char* pString2)
{
	ExitPrompt( (DWORD_PTR)pString, (DWORD_PTR)pString2);
}

void dbEmptyChecklist( void )
{
	EmptyChecklist ( );
}

int dbChecklistQuantity( void )
{
	return ChecklistQuantity ( );
}

int dbChecklistValueA( int iIndex )
{
	return ChecklistValueA(  iIndex );
}

int dbChecklistValueB( int iIndex )
{
	return ChecklistValueB(  iIndex );
}

int dbChecklistValueC( int iIndex )
{
	return ChecklistValueC(  iIndex );
}

int dbChecklistValueD( int iIndex )
{
	return ChecklistValueD(  iIndex );
}

float dbChecklistFValueA( int iIndex )
{
	DWORD dwReturn = ChecklistFValueA(  iIndex );
	
	return *( float* ) &dwReturn;
}

float dbChecklistFValueB( int iIndex )
{
	DWORD dwReturn = ChecklistFValueB(  iIndex );
	
	return *( float* ) &dwReturn;
}

float dbChecklistFValueC( int iIndex )
{
	DWORD dwReturn = ChecklistFValueC(  iIndex );
	
	return *( float* ) &dwReturn;
}

float dbChecklistFValueD( int iIndex )
{
	DWORD dwReturn = ChecklistFValueD(  iIndex );
	
	return *( float* ) &dwReturn;
}

char* dbChecklistString( int iIndex )
{
	static char* szReturn = NULL;
	DWORD		 dwReturn = ChecklistString ( NULL, iIndex );

	szReturn = ( char* ) dwReturn;

	return szReturn;

	//return ChecklistString(  pDestStr,  iIndex );
}

void dbDLLLoad( DWORD_PTR pDLLFile, int dllid )
{
	DLLLoad(  pDLLFile,  dllid );
}

void dbDLLDelete( int dllid )
{
	DLLDelete(  dllid );
}

int dbDLLExist( int dllid )
{
	return DLLExist( dllid );
}

int dbDLLCallExist( int dllid, char* pDLLFunction )
{
	return DLLCallExist(  dllid,  (DWORD_PTR)pDLLFunction );
}

DWORD dbCallDLL( int dllid, char* pDLLFunction)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3, P4);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3, P4, P5);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3, P4, P5, P6);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3, P4, P5, P6, P7);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8)
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3, P4, P5, P6, P7, P8);
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8,DWORD P9 )
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3, P4, P5, P6, P7, P8, P9 );
}

DWORD dbCallDLL( int dllid, char* pDLLFunction, DWORD P1,DWORD P2,DWORD P3,DWORD P4,DWORD P5,DWORD P6,DWORD P7,DWORD P8,DWORD P9,DWORD P10 )
{
	return CallDLL(  dllid,  (DWORD_PTR)pDLLFunction,  P1, P2, P3, P4, P5, P6, P7, P8, P9, P10 );
}

DWORD dbCallDLLX( int dllid, char* pDLLFunction, DWORD pDataPtr, DWORD dwNumberOfDWORDS )
{
	return CallDLLX(  dllid,  (DWORD_PTR)pDLLFunction,  pDataPtr,  dwNumberOfDWORDS );
}

void* dbGetGlobalStructure ( void )
{
	return GetGlobalStructure ( );
}

void dbLoadDLL ( char* pDLLFile, int dllid )
{
	dbDLLLoad ( (DWORD_PTR)pDLLFile, dllid );
}

// lee - 300706 - GDK fixes
//void dbLoadDLL ( DWORD pDLLFile, int dllid ) { dbDLLLoad ( pDLLFile, dllid ); }
void dbDeleteDLL ( int dllid ) { dbDLLDelete ( dllid ); }
int	dbExistDLL ( int dllid ) { return dbDLLExist ( dllid ); }
//int	dbDLLCallExist ( int dllid, char* pDLLFunction ) { return dbDLLCallExist ( dllid, (DWORD_PTR)pDLLFunction ); }
int	dbSystemTmemAvailable ( void ) { return dbSystemTMEMAvailable (); }
int	dbSystemDmemAvailable ( void ) { return dbSystemDMEMAvailable (); }
int	dbSystemSmemAvailable ( void ) { return dbSystemSMEMAvailable (); }
void dbDisableEscapekey(void)
{
	DisableEscapeKey ( );
}
void dbEnableEscapekey(void)
{
	EnableEscapeKey ( );
}

#endif


//////////////////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////