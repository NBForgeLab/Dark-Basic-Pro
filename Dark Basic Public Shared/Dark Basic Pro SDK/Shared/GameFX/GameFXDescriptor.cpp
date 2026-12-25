// GameFXDescriptor.cpp — v1 C-ABI surface for the GameFX plugin.
//
// Additive migration step: the legacy mangled exports and GameFX.rc string
// table are untouched. This TU contributes exactly three undecorated
// exports plus a read-only command descriptor generated from
// DarkSDKMore/GameFX/GameFX.rc.
//
// NOTE: this plugin's plain Constructor(void)/Destructor(void) stay on the
// legacy path like File/System, so onLoad/onUnload are nullptr by policy
// until the lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/GameFX/GameFX.rc"
//     GameFX --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/GameFX/GameFX.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/GameFX"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "GameFX.h"
#include "..\Core\DbpPluginAbi.h"

#include "GameFX_descriptor.inc"
#include "GameFX_c_wrappers.inc"
