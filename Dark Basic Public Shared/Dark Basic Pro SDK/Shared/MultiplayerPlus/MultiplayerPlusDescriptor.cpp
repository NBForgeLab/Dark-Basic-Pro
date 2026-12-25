// MultiplayerPlusDescriptor.cpp — v1 C-ABI surface for the MultiplayerPlus plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Script1.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/MultiplayerPlus/Script1.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/MultiplayerPlus/Script1.rc"
//     MultiplayerPlus --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/MultiplayerPlus/Multiplayer.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/MultiplayerPlus"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "Multiplayer.h"
#include "..\Core\DbpPluginAbi.h"

#include "MultiplayerPlus_descriptor.inc"
#include "MultiplayerPlus_c_wrappers.inc"
