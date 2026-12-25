// Basic2DDescriptor.cpp — v1 C-ABI surface for the Basic2D plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Basic2D.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Basic2D/Basic2D.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE) needs an instance handle from
// the legacy path, so onLoad/onUnload are nullptr by design until the
// lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Basic2D/Basic2D.rc"
//     Basic2D --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Basic2D/CBasic2DC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Basic2D"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CBasic2DC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Basic2D_descriptor.inc"
#include "Basic2D_c_wrappers.inc"
