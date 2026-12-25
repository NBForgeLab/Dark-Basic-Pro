// MemblocksDescriptor.cpp — v1 C-ABI surface for the Memblocks plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Memblocks.rc string table are untouched. This
// TU contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Memblocks/Memblocks.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Memblocks/Memblocks.rc"
//     Memblocks --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Memblocks/CMemblocks.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Memblocks"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CMemblocks.h"
#include "..\Core\DbpPluginAbi.h"

#include "Memblocks_descriptor.inc"
#include "Memblocks_c_wrappers.inc"
