// LightDescriptor.cpp — v1 C-ABI surface for the Light plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Light.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Light/Light.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE) needs an instance handle from
// the legacy path, so onLoad/onUnload are nullptr by design until the
// lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Light/Light.rc"
//     Light --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Light/CLightC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Light"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CLightC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Light_descriptor.inc"
#include "Light_c_wrappers.inc"
