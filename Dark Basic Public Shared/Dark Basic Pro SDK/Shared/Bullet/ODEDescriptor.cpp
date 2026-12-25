// ODEDescriptor.cpp — v1 C-ABI surface for the ODE physics plugin.
//
// Additive migration step: the legacy mangled exports and Bullet Script1.RC
// string table are untouched. This TU contributes exactly three undecorated
// exports plus a read-only command descriptor generated from
// DarkSDK/Bullet/Script1.RC.
//
// NOTE: this plugin declares no Constructor lifecycle entry point, so
// onLoad/onUnload are nullptr by policy until the lifecycle design lands
// — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Bullet/Script1.RC"
//     ODE --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Bullet/BulletPhysics.H"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Bullet"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "BulletPhysics.H"
#include "..\Core\DbpPluginAbi.h"

#include "ODE_descriptor.inc"
#include "ODE_c_wrappers.inc"
