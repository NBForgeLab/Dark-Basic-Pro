// VectorsDescriptor.cpp — v1 C-ABI surface for the Vectors plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Vectors.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Vectors/Vectors.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE) needs an instance handle from
// the legacy path, so onLoad/onUnload are nullptr by design until the
// lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Vectors/Vectors.rc"
//     Vectors --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Vectors/cVectorC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Vectors"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "cVectorC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Vectors_descriptor.inc"
#include "Vectors_c_wrappers.inc"
