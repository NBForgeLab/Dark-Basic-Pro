#ifndef _CSOUND_H_
#define _CSOUND_H_

//////////////////////////////////////////////////////////////////////////////////
// INCLUDES / LIBS ///////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////
#include <windows.h>
#include <mmreg.h>

#include "CSoundManagerC.h"
#include "CSoundDataC.h"

// Forward declarations preserve exact legacy x64 export names without DirectSound.
struct IDirectSound8;
struct IDirectSound3DBuffer;

//////////////////////////////////////////////////////////////////////////////////
// DEFINES ///////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

#ifndef DARKSDK_COMPILE
	#define DARKSDK __declspec ( dllexport )
	#define DBPRO_GLOBAL
#else
	#define DARKSDK static
	#define DBPRO_GLOBAL static
#endif

//////////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTIONS //////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////////

DARKSDK void Constructor		( HWND hWnd );
DARKSDK void Destructor			( void );
DARKSDK void SetErrorHandler	( LPVOID pErrorHandlerPtr );
DARKSDK void PassCoreData		( LPVOID pGlobPtr );
DARKSDK void RefreshD3D			( int iMode );
DARKSDK void Update				( void );

#ifdef DARKSDK_COMPILE
	void ConstructorSound		( HWND hWnd );
	void DestructorSound		( void );
	void SetErrorHandlerSound	( LPVOID pErrorHandlerPtr );
	void PassCoreDataSound		( LPVOID pGlobPtr );
	void RefreshD3DSound		( int iMode );
	void UpdateSound			( void );
#endif

DARKSDK bool UpdatePtr ( int iID );
DARKSDK sSoundData* GetSound( int iID );

// loading commands
DARKSDK void LoadSound			   ( LPSTR szFilename, int iID );
DARKSDK void LoadSound			   ( LPSTR szFilename, int iID, int iFlag );
DARKSDK void LoadSound			   ( LPSTR szFilename, int iID, int iFlag, int iSilentFail );
DARKSDK void LoadSound			   ( LPSTR szFilename, int iID, int iFlag, int iSilentFail, int iGlobalSound );
DARKSDK void CloneSound			   ( int iDestination, int iSource );
DARKSDK void DeleteSound		   ( int iID );

// playing commands
DARKSDK void PlaySound			   ( int iID );
DARKSDK void PlaySoundOffset	   ( int iID, int iOffset );
DARKSDK void LoopSound			   ( int iID );
DARKSDK void LoopSound			   ( int iID, int iStart );
DARKSDK void LoopSound			   ( int iID, int iStart, int iEnd );
DARKSDK void LoopSound			   ( int iID, int iStart, int iEnd, int iInitialPos );

DARKSDK void StopSound			   ( int iID );
DARKSDK void ResumeSound		   ( int iID );
DARKSDK void PauseSound			   ( int iID );

// sound properties commands
DARKSDK void SetSoundPan           ( int iID, int iPan );
DARKSDK void SetSoundSpeed		   ( int iID, int iFrequency );
DARKSDK void SetSoundVolume		   ( int iID, int iVolume );

// recording commands
DARKSDK void RecordSound           ( int iID );
DARKSDK void RecordSound		   ( int iID, int iCaptureDuration );
DARKSDK void StopRecordingSound    ( void );
DARKSDK void SaveSound             ( LPSTR szFilename, int iID );

// 3D sound commands
DARKSDK void Load3DSound           ( LPSTR szFilename, int iID );
DARKSDK void Load3DSound           ( LPSTR szFilename, int iID, int iSilentFail );
DARKSDK void Load3DSound           ( LPSTR szFilename, int iID, int iSilentFail, int iGlobalSound );
DARKSDK void PositionSound         ( int iID, float fX, float fY, float fZ );
DARKSDK void PositionListener	   ( float fX, float fY, float fZ );
DARKSDK void RotateListener		   ( float fX, float fY, float fZ );
DARKSDK void ScaleListener		   ( float fScale );
DARKSDK void SetEAX				   ( int iEffect );

// get properties commands
DARKSDK int  GetSoundExist         ( int iID );
DARKSDK int  GetSoundType          ( int iID );
DARKSDK int  GetSoundPlaying       ( int iID );
DARKSDK int  GetSoundLooping       ( int iID );
DARKSDK int  GetSoundPaused        ( int iID );
DARKSDK int  GetSoundPan           ( int iID );
DARKSDK int  GetSoundSpeed         ( int iID );
DARKSDK int  GetSoundVolume        ( int iID );

// get 3D properties commands
DARKSDK DWORD  GetSoundPositionXEx     ( int iID );
DARKSDK DWORD  GetSoundPositionYEx     ( int iID );
DARKSDK DWORD  GetSoundPositionZEx     ( int iID );
DARKSDK DWORD  GetListenerPositionXEx  ( void );
DARKSDK DWORD  GetListenerPositionYEx  ( void );
DARKSDK DWORD  GetListenerPositionZEx  ( void );
DARKSDK DWORD  GetListenerAngleXEx     ( void );
DARKSDK DWORD  GetListenerAngleYEx     ( void );
DARKSDK DWORD  GetListenerAngleZEx     ( void );

// SDK Functions
DARKSDK float  GetSoundPositionX     ( int iID );
DARKSDK float  GetSoundPositionY     ( int iID );
DARKSDK float  GetSoundPositionZ     ( int iID );

DARKSDK void GetSoundData( int iID, DWORD* dwBitsPerSecond, DWORD* Frequency, DWORD* Duration, LPSTR* pData, DWORD* dwDataSize, bool bLockData, WAVEFORMATEX* wfx );
DARKSDK void SetSoundData( int iID, DWORD dwBitsPerSecond, DWORD Frequency, DWORD Duration, LPSTR pData, DWORD dwDataSize, WAVEFORMATEX wfx );
DARKSDK IDirectSound8* GetSoundInterface ( void );
DARKSDK IDirectSound3DBuffer* GetSoundBuffer ( int iID );

#ifdef DARKSDK_COMPILE
		void dbLoadSound				( LPSTR szFilename, int iID );
		void dbLoadSound				( LPSTR szFilename, int iID, int iFlag );
		void dbCloneSound				( int iDestination, int iSource );
		void dbDeleteSound				( int iID );

		void dbPlaySound				( int iID );
		void dbPlaySound				( int iID, int iOffset );
		void dbLoopSound				( int iID );
		void dbLoopSound				( int iID, int iStart );
		void dbLoopSound				( int iID, int iStart, int iEnd );
		void dbLoopSound				( int iID, int iStart, int iEnd, int iInitialPos );

		void dbStopSound				( int iID );
		void dbResumeSound				( int iID );
		void dbPauseSound				( int iID );

		void dbSetSoundPan				( int iID, int iPan );
		void dbSetSoundSpeed			( int iID, int iFrequency );
		void dbSetSoundVolume			( int iID, int iVolume );
		void dbSetSoundVolumeEx			( int iID, int iDecibels );

		void dbRecordSound				( int iID );
		void dbRecordSound				( int iID, int iCaptureDuration );
		void dbStopRecordingSound		( void );
		void dbSaveSound				( LPSTR szFilename, int iID );

		void dbLoad3DSound				( LPSTR szFilename, int iID );
		void dbPositionSound			( int iID, float fX, float fY, float fZ );
		void dbPositionListener			( float fX, float fY, float fZ );
		void dbRotateListener			( float fX, float fY, float fZ );
		void dbScaleListener			( float fScale );
		void dbSetEAX					( int iEffect );

		int  dbSoundExist         		( int iID );
		int  dbSoundType          		( int iID );
		int  dbSoundPlaying       		( int iID );
		int  dbSoundLooping       		( int iID );
		int  dbSoundPaused        		( int iID );
		int  dbSoundPan           		( int iID );
		int  dbSoundSpeed				( int iID );
		int  dbSoundVolume				( int iID );

		float  dbSoundPositionX			( int iID );
		float  dbSoundPositionY			( int iID );
		float  dbSoundPositionZ			( int iID );
		float  dbListenerPositionX		( void );
		float  dbListenerPositionY		( void );
		float  dbListenerPositionZ		( void );
		float  dbListenerAngleX			( void );
		float  dbListenerAngleY			( void );
		float  dbListenerAngleZ			( void );

		float  dbGetSoundPositionX		( int iID );
		float  dbGetSoundPositionY		( int iID );
		float  dbGetSoundPositionZ		( int iID );
		float  dbGetListenerPositionX	( int iID );
		float  dbGetListenerPositionY	( int iID );
		float  dbGetListenerPositionZ	( int iID );
		float  dbGetListenerAngleX		( int iID );
		float  dbGetListenerAngleY		( int iID );
		float  dbGetListenerAngleZ		( int iID );

		void   dbGetSoundData			( int iID, DWORD* dwBitsPerSecond, DWORD* Frequency, DWORD* Duration, LPSTR* pData, DWORD* dwDataSize, bool bLockData, WAVEFORMATEX* wfx );
		void   dbSetSoundData			( int iID, DWORD dwBitsPerSecond, DWORD Frequency, DWORD Duration, LPSTR pData, DWORD dwDataSize, WAVEFORMATEX wfx );
#else
		DARKSDK void dbSetSoundVolumeEx	( int iID, int iDecibels );
#endif

#endif // _CSOUND_H_
