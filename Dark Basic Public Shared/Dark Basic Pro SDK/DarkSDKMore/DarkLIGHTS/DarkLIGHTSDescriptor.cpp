// DarkLIGHTSDescriptor.cpp — v1 C-ABI surface for the DarkLIGHTS plugin.
//
// Additive migration step: the legacy mangled exports, Destructor
// handshake, and LightMapper.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDKMore/DarkLIGHTS/LightMapper.rc.
//
// NOTE: this plugin declares no Constructor lifecycle entry point, so
// onLoad/onUnload are nullptr by policy until the lifecycle design lands
// — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/DarkLIGHTS/LightMapper.rc"
//     DarkLIGHTS --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/DarkLIGHTS/Light.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/DarkLIGHTS"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "Light.h"
#include "..\..\Shared\Core\DbpPluginAbi.h"

#include "DarkLIGHTS_descriptor.inc"
#include "DarkLIGHTS_c_wrappers.inc"
