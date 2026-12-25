#pragma once
// EXEBlock.h: interface for the CEXEBlock class.

// Includes used for DX check
#include <windows.h>
#include <stdio.h>
#include <cstdint>
#include <string>

// Safe Macros
#include "macros.h"

// v1 C-ABI plugin surface (staged integration; dormant until the compiler
// emits canonical tokens — see design doc 2026-09-06-dbp-plugin-abi-design).
#include "PluginManager.h"
#include "PluginThunk.h"
#include "PluginHost.h"

#include <unordered_map>
#include <vector>

// GDI CoreDLL Typedefs
typedef void				( *GDI_RetVoidParamLPVOID )				( LPVOID );
typedef void				( *GDI_RetVoidParamLPVOIDDWORD )		( LPVOID, DWORD );
typedef void				( *GDI_RetVoidParamLPVOID2 )			( LPVOID, LPVOID );
typedef void				( *GDI_RetVoidParamVoidPFN )			( void );
typedef void				( *GDI_RetVoidParamLPSTR2 )				( LPSTR, LPSTR );
typedef DWORD				( *GDI_RetDWORDParamDWORDHINSTLPPFN )	( DWORD, HINSTANCE );
typedef DWORD				( *GDI_RetDWORDParamDWORD3HINSTLPPFN )	( DWORD, DWORD, DWORD, HINSTANCE );
typedef DWORD				( *GDI_RetDWORDParamDWORD4HINSTLPPFN )	( DWORD, DWORD, DWORD, DWORD, HINSTANCE );
typedef DWORD				( *GDI_RetDWORDParamDWORD4HINSTLPSTRPFN )	( DWORD, DWORD, DWORD, DWORD, HINSTANCE, LPSTR );
typedef DWORD				( *GDI_RetDWORDParamPASSDLLS )			( HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE, HINSTANCE );
typedef void*				( *GDI_RetLPVOIDParamVoidPFN )			( void );
typedef DWORD				( *GDI_RetDWORDParamVoidPFN )			( void );
typedef void*				( *GDI_CreateSpacePFN )					( DWORD );
// Teardown helpers receive pointer-sized addresses/handles. DeleteVarItem is
// given the ADDRESS of a variable slot (it frees the 8-byte handle stored
// there); UnDim is given the array HANDLE value itself and returns it zeroed.
typedef void				( *GDI_RetVoidParamDWORDPTRPFN )		( DWORD_PTR* );
typedef DWORD_PTR			( *GDI_RetDWORDPTRParamDWORDPTRPFN )	( DWORD_PTR );
typedef int					( *GDI_RetIntParamVoidPFN )				( void );

// DLL Function Typdefs
typedef void				( *DLL_Constructor )					( void );
typedef void				( *DLL_Destructor )						( void );
typedef void 				( *DLL_PassCore )						( LPVOID );
typedef void				( *DLL_SetErrorHandle )					( LPVOID );
typedef void				( *DLL_OptionalSecurityCode )			( int );
typedef void				( *DLL_Update )							( void );

// Image Function Typdefs
typedef void				( *IMAGE_RetVoidParamVoidPFN )      ( void );
typedef void				( *IMAGE_RetVoidParamHINSTANCEPFN ) ( HINSTANCE );

// Image Function Pointers
extern IMAGE_RetVoidParamVoidPFN			g_Image_Constructor;				// constructor
extern IMAGE_RetVoidParamVoidPFN			g_Image_Destructor;					// destructor

// Transforms Function Pointers
extern DLL_Constructor						g_Transforms_Constructor;
extern DLL_Destructor						g_Transforms_Destructor;
extern DLL_Update							g_Transforms_Update;

// Sprite Function Typdefs
typedef void				( *SPRITES_RetVoidParamVoidPFN )      ( void );
typedef void                ( *SPRITES_RetVoidParamHINSTANCE2PFN )  ( HINSTANCE, HINSTANCE );

// Sprite Function Pointers
extern SPRITES_RetVoidParamHINSTANCE2PFN	g_Sprites_Constructor;
extern SPRITES_RetVoidParamVoidPFN			g_Sprites_Destructor;
extern SPRITES_RetVoidParamVoidPFN			g_Sprites_Update;

// EXEBlock Class Defenition
class CEXEBlock  
{
	public:
		CEXEBlock();
		virtual ~CEXEBlock();

		void			Clear(void);
		bool			StartInfo(LPSTR pUnpackFolderName, DWORD dwEncryptionKey);
		bool			Load(char* filename);
		bool			LoadValue(HANDLE hFile, DWORD* Value);
		bool			LoadBlock(HANDLE hFile, LPSTR* pMem, DWORD dwSize);
		bool			LoadValueArray(HANDLE hFile, DWORD** pArray, DWORD* Count);
		bool			LoadValueArray(HANDLE hFile, std::uint64_t** pArray, DWORD* Count);
		bool			LoadValueArrayBytes(HANDLE hFile, void** pArray, DWORD* Count, DWORD dwType);
		bool			LoadValueArrayBytes(HANDLE hFile, void** pArray, DWORD* Count);
		bool			LoadStringArray(HANDLE hFile, uintptr_t** pArray, DWORD* dwSize);
		bool			Save(char* filename);
		bool			SaveValue(HANDLE hFile, DWORD* Value);
		bool			SaveBlock(HANDLE hFile, LPSTR* pMem, DWORD dwSize);
		bool			SaveValueArray(HANDLE hFile, DWORD** pArray, DWORD* Count);
		bool			SaveValueArray(HANDLE hFile, std::uint64_t** pArray, DWORD* Count);
		bool			SaveValueArrayBytes(HANDLE hFile, void** pArray, DWORD* Count);
		bool			SaveStringArray(HANDLE hFile, uintptr_t** pArray, DWORD* dwSize);
		DWORD*			CreateArray(DWORD dwCount,DWORD dwType);
		DWORD*			CreateArray(DWORD dwCount);
		uintptr_t*		CreatePtrArray(DWORD dwCount);
		bool			RecreateArray(DWORD** pArray, DWORD dwCount, DWORD NewCount);
		bool			RecreateArray(uintptr_t** pArray, DWORD dwCount, DWORD NewCount);
		void			DeleteArrayContents(uintptr_t* pArray, DWORD dwCount);
		bool			FileExists(LPSTR pFilename);

		bool			CheckIfGotLatestDirectX ( bool bSilent );
		bool			Init(HINSTANCE hInstance, bool bResult, LPSTR* pReturnError, LPSTR pCmdLine);
		bool			InitDebug(HINSTANCE hInstance, LPVOID pDHookA, LPVOID pDHookB, LPVOID pDHookC, bool bResult, LPSTR* pReturnError, LPSTR pCmdLine, bool bMiniInit);
		bool			InitMini(LPVOID pDHookS, LPVOID pDHookJ, LPVOID pDHookR, bool bResult, LPSTR* pReturnError);
		bool			Run(bool bResult);
		bool			RunFrom(bool bResult, DWORD dwOffset);
		void			Free(void);
		void			FreeUptoDisplay(void);

		[[nodiscard]] uint8_t* GetMachineCodeBlockBytePointer() const noexcept { return reinterpret_cast<uint8_t*>(m_pMachineCodeBlock); }

		// Diagnostic text describing why the most recent Load() failed. Empty
		// when Load() succeeded. Survives the Clear() performed on failure so
		// callers can report the exact failing step instead of exiting silently.
		[[nodiscard]] const std::string& GetLoadError() const noexcept { return m_LoadError; }

	public:

		// General Flags
		bool			m_bEXEBlockPresent;
		std::string		m_LoadError;

		// Executable Settings
		DWORD			m_dwInitialDisplayMode;
		DWORD			m_dwInitialDisplayWidth;
		DWORD			m_dwInitialDisplayHeight;
		DWORD			m_dwInitialDisplayDepth;
		LPSTR			m_pInitialAppName;
		std::string		m_OriginalFolderName;
		std::string		m_UnpackFolderName;
		std::string		m_AbsoluteAppFile;
		DWORD			m_dwEncryptionKey;

		// DLL Data
		DWORD			m_dwNumberOfDLLs;
		DWORD*			m_pDLLIndexArray;
		uintptr_t*		m_pDLLFilenameArray;
		DWORD*			m_pDLLLoadedAlreadyArray;

		// MCB Reference Data
		DWORD			m_dwNumberOfReferences;
		DWORD*			m_pRefArray;
		DWORD*			m_pRefTypeArray;
		std::uint64_t*	m_pRefIndexArray;
		DWORD*			m_pRefWidthArray;
		DWORD*			m_pRefRelEndArray;

		// Runtime Error and Escape Value cells. The generated x86-64 code
		// accesses these with full 64-bit (REX.W) operand size, so the cells
		// must be native 64-bit - adjacent 32-bit cells would be spanned by a
		// single 8-byte access and corrupt each other.
		DWORD_PTR		m_dwRuntimeErrorDWORD;
		DWORD_PTR		m_dwRuntimeErrorLineDWORD;
		DWORD_PTR		m_dwEscapeValueDWORD;

		// Runtime Error String Database
		DWORD			m_dwNumberOfRuntimeErrorStrings;
		uintptr_t*		m_pRuntimeErrorStringsArray;

		// Machine Code Block (MCB)
		DWORD			m_dwSizeOfMCB;
		std::uint8_t*	m_pMachineCodeBlock;
		DWORD			m_dwStartOfMiniMC;

		// Commands Data
		DWORD			m_dwNumberOfCommands;
		DWORD*			m_pCommandDLLIdArray;
		uintptr_t*		m_pCommandDLLCallArray;

		// Strings Data
		DWORD			m_dwNumberOfStrings;
		uintptr_t*		m_pStringsArray;

		// Data Statements Data
		DWORD			m_dwNumberOfDataItems;
		LPSTR			m_pDataArray;
		uintptr_t*		m_pDataStringsArray;

		// Variable Space Data
		DWORD			m_dwOldVariableSpaceSize;
		DWORD			m_dwVariableSpaceSize;
		LPSTR			m_pVariableSpace;

		// Datat Statement Space Data
		DWORD			m_dwOldDataSpaceSize;
		DWORD			m_dwDataSpaceSize;
		LPSTR			m_pDataSpace;

		// Dynamic Variable Offset Array (points into VarSpace)
		DWORD			m_dwDynamicVarsQuantity;
		DWORD*			m_pDynamicVarsArray;
		DWORD*			m_pDynamicVarsArrayType;

		// New U71 - stores structure patterns
		DWORD			m_dwUsertypeStringPatternQuantity;
		LPSTR			m_pUsertypeStringPatternArray;

		// v1 C-ABI plugin state: descriptor registration fills m_pluginManager,
		// BuildV1HostServices arms m_hostServices, ResolveExeCommandAddress
		// bridges canonical tokens to pooled W^X thunks in m_thunkPool.
		dbp::plugin::PluginManager	m_pluginManager;
		dbp::plugin::PluginHostCore	m_hostCore;
		DbpHostServices	m_hostServices{};
		DbpCallContext	m_thunkContext{};
		bool			m_hostServicesReady = false;
		dbp::plugin::ThunkArena	m_thunkPool;
		std::unordered_map<const DbpCommandDesc*, uintptr_t>	m_thunkCache;

		bool			RegisterV1Descriptor(LPCSTR pDLLName, HMODULE hMod, LPSTR* pReturnError);
		void			BuildV1HostServices(void);
		uintptr_t		ResolveExeCommandAddress(LPCSTR pStr, HMODULE hMod, DWORD dll, LPSTR* pReturnError);
		uintptr_t		EmitCommandThunk(const DbpCommandDesc& cmd, std::string& detail);
};
