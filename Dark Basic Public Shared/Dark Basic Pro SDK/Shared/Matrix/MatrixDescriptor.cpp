// MatrixDescriptor.cpp — v1 C-ABI surface for the Matrix plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Matrix.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Matrix/Matrix.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE, HINSTANCE) needs instance
// handles from the legacy path, so onLoad/onUnload are nullptr by design
// until the lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Matrix/Matrix.rc"
//     Matrix --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Matrix/CMatrixC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Matrix"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CMatrixC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Matrix_descriptor.inc"
#include "Matrix_c_wrappers.inc"
