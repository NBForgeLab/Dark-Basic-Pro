// AnimationDescriptor.cpp — v1 C-ABI surface for the Animation plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Animation.rc string table are untouched. This
// TU contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Animation/Animation.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Animation/Animation.rc"
//     Animation --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Animation/CAnimation.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Animation"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CAnimation.h"
#include "..\Core\DbpPluginAbi.h"

#include "Animation_descriptor.inc"
#include "Animation_c_wrappers.inc"
