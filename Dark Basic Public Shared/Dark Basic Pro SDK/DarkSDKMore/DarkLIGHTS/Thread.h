#ifndef THREAD_H
#define THREAD_H

#include <windows.h>
#include <process.h>

class Thread
{

private:

	//to avoid casting from MyThread* to void* to Thread*
	struct sThisStruct
	{
		Thread* pThis;
	};

	HANDLE pThread;
	UINT iThreadID;

	static unsigned __stdcall EntryPoint( void *pParams )
    {
		sThisStruct *pTS = (sThisStruct*) pParams;
		Thread* pThis = pTS->pThis;
		delete pTS;

		return pThis->Run();
    }

protected:

	virtual unsigned Run( ) = 0;
	
public:

	Thread( )
	{
		pThread = 0;
		iThreadID = 0;
	}

	virtual ~Thread( )
	{
		if ( pThread )
		{
			CloseHandle( pThread );
			pThread = 0;
		}
	}

	bool Start( )
	{
		if ( pThread )
		{
			Join( );
		}

		sThisStruct *pTS = new sThisStruct();
		pTS->pThis = this;

		HANDLE h = (HANDLE)_beginthreadex( NULL, 0, EntryPoint, (void*) pTS, 0, &iThreadID );
		if ( !h )
		{
			delete pTS;
			pThread = 0;
			return false;
		}
		pThread = h;
		return true;
	}

	void Join( )
	{
		if ( pThread )
		{
			WaitForSingleObject( pThread, INFINITE );
			CloseHandle( pThread );
			pThread = 0;
		}
	}
};

#endif