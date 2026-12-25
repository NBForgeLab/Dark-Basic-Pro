// BitmapDescriptor.cpp — v1 C-ABI surface for the Bitmap plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Bitmap.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Bitmap/Bitmap.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE) needs an instance handle from
// the legacy path, so onLoad/onUnload are nullptr by design until the
// lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Bitmap/Bitmap.rc"
//     Bitmap --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Bitmap/CBitmapC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Bitmap"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CBitmapC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Bitmap_descriptor.inc"
#include "Bitmap_c_wrappers.inc"
