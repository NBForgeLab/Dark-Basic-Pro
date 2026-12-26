// ODEDescriptor.cpp — v1 C-ABI surface for the real ODE physics plugin.
//
// Additive migration step: the legacy mangled exports and Shared/ODE/ODE.rc
// string table are untouched. This TU contributes exactly three undecorated
// exports plus a read-only command descriptor generated from
// Shared/ODE/ODE.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/ODE/ODE.rc"
//     ODE --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/ODE/ODEPhysics.H"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/ODE"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "ODEPhysics.H"
#include "..\Core\DbpPluginAbi.h"

#include "ODE_descriptor.inc"
#include "ODE_c_wrappers.inc"
