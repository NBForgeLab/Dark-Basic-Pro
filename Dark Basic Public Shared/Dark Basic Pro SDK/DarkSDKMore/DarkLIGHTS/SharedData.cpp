#include "SharedData.h"

SharedData::SharedData( )
{
	strcpy_s ( pStatus, 256, "" );
	pMutex = CreateMutex( NULL, FALSE, NULL );
	pTextureLockMutex = CreateMutex( NULL, FALSE, NULL );
	bComplete.store(false, std::memory_order_relaxed);
	bTerminate.store(false, std::memory_order_relaxed);
	fPercentage.store(0.0f, std::memory_order_relaxed);
}

SharedData::~SharedData( )
{
	CloseHandle( pMutex );
	CloseHandle( pTextureLockMutex );
}

bool SharedData::SetStatus( const char *pMessage, float percent )
{
	DWORD dwResult = WaitForSingleObject( pMutex, 3000 );

	if ( dwResult == WAIT_OBJECT_0 )
	{
		strcpy_s( pStatus, 255, pMessage );
		fPercentage.store(percent, std::memory_order_release);

		ReleaseMutex( pMutex );

		return true;
	}

	return false;
}

bool SharedData::GetStatus( char *pOutStr )
{
	DWORD dwResult = WaitForSingleObject( pMutex, 3000 );

	if ( dwResult == WAIT_OBJECT_0 )
	{
		strcpy_s( pOutStr, 255, pStatus );
		
		ReleaseMutex( pMutex );

		return true;
	}

	return false;
}

void SharedData::SetComplete( bool complete )
{
	bComplete.store(complete, std::memory_order_release);
}

bool SharedData::GetComplete( )
{
	return bComplete.load(std::memory_order_acquire);
}

float SharedData::GetPercent( )
{
	return fPercentage.load(std::memory_order_acquire);
}

void SharedData::SetTerminate( bool terminate )
{
	if (terminate)
	{
		BakeResult pending = BakeResult::Pending;
		result.compare_exchange_strong(pending, BakeResult::Cancelled);
	}
	bTerminate.store(terminate, std::memory_order_release);
}

bool SharedData::GetTerminate( )
{
	return bTerminate.load(std::memory_order_acquire);
}

bool SharedData::GrabTextureLockMutex( )
{
	DWORD dwResult = WaitForSingleObject( pTextureLockMutex, 5000 );

	if ( dwResult == WAIT_OBJECT_0 )
	{
		return true;
	}

	return false;
}

void SharedData::ReleaseTextureLockMutex( )
{
	ReleaseMutex( pTextureLockMutex );
}