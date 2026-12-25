// Basic3DDescriptor.cpp — v1 C-ABI surface for the Basic3D plugin.
//
// Additive migration step: the legacy mangled exports and Objects.rc
// string table are untouched. This TU contributes exactly three undecorated
// exports plus a read-only command descriptor generated from
// DarkSDK/Objects/Objects.rc.
//
// NOTE: this plugin declares no Constructor/Destructor lifecycle entry
// points, so onLoad/onUnload are nullptr by design — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Objects/Objects.rc"
//     Basic3D --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Objects/CObjectsNewC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Objects"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CObjectsNewC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Basic3D_descriptor.inc"
#include "Basic3D_c_wrappers.inc"
