// SystemDescriptor.cpp — v1 C-ABI surface for the System plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and System.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/System/System.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/System/System.rc"
//     System --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/System/CSystemC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/System"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CSystemC.h"
#include "..\Core\DbpPluginAbi.h"

#include "System_descriptor.inc"
#include "System_c_wrappers.inc"
