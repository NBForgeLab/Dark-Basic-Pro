#ifndef LMGLOBAL_H
#define LMGLOBAL_H

#include <windows.h>
#include <stdio.h>
#include <intrin.h>

#include "SharedData.h"

//#include <stdlib.h>
//#include <time.h>

extern SharedData *g_pShared;
extern int g_iLightmapFileFormat;

namespace darklights
{
// GetAsyncKeyState also reports a previous press in bit 0. Only bit 15 means held.
inline bool EscapeDown( SHORT state = GetAsyncKeyState(VK_ESCAPE) ) noexcept
{
	return (state & 0x8000) != 0;
}

inline bool CancelRequested()
{
	if ( EscapeDown() && g_pShared ) g_pShared->SetTerminate(true);
	return g_pShared && g_pShared->GetTerminate();
}

// The collision mode belongs to the object. Each mesh supplies its own texture and UVs.
inline bool UseTransparentFaces( int mode, bool hasTexture, DWORD stride, DWORD u, DWORD v ) noexcept
{
	const DWORD components = stride / sizeof(float);
	return mode > 0 && hasTexture && u > 0 && v > 0 && u < components && v < components;
}
}

// x64 replacement for the legacy FLD/FISTP inline assembly. CVTSS2SI keeps
// the identical MXCSR round-to-nearest-even behaviour; a plain (int) cast
// would truncate instead and change lightmap pixel results.
inline int FtoI( float f )
{
	return _mm_cvtss_si32( _mm_set_ss( f ) );
}

#endif