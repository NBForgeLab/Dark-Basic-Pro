// SoundDescriptor.cpp — v1 C-ABI surface for the Sound plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Sound.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Sound/Sound.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Sound/Sound.rc"
//     Sound --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Sound/CSoundC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Sound"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CSoundC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Sound_descriptor.inc"
#include "Sound_c_wrappers.inc"
