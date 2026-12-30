#ifndef SHAREDDATA_H
#define SHAREDDATA_H

#include <windows.h>
#include <process.h>
#include <atomic>

// Polling signals that workers stopped. Success is published only after
// saving textures and applying the UVs on the render thread.
enum class BakeResult : int { Failed = -2, Cancelled = -1, Pending = 0, Saved = 1 };

class SharedData
{
	
private:

	char pStatus[256];
	std::atomic<float> fPercentage;
	std::atomic<bool> bComplete;
	std::atomic<BakeResult> result{BakeResult::Pending};
	std::atomic<bool> bTerminate;
	HANDLE pMutex;

	HANDLE pTextureLockMutex;

public:

	SharedData( );
	~SharedData( );

	bool SetStatus( const char* pMessage, float percent );
	void SetComplete( bool complete );
	BakeResult Result() const { return result.load(); }
	void Fail() { result.store(BakeResult::Failed); SetTerminate(true); }
	void MarkSaved() { result.store(BakeResult::Saved); }
	bool GetStatus( char* pOutStr );
	float GetPercent( );
	bool GetComplete( );

	void SetTerminate( bool terminate );
	bool GetTerminate( );

	bool GrabTextureLockMutex( ); //waits thread until available
	void ReleaseTextureLockMutex( );
};

#endif