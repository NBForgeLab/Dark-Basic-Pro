// EnhancementsDescriptor.cpp — v1 C-ABI surface for the Enhancements plugin.
//
// Additive migration step: the legacy mangled exports, Destructor
// handshake, and commands.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDKMore/Enhancements/commands.rc.
//
// NOTE: this plugin declares no Constructor lifecycle entry point, so
// onLoad/onUnload are nullptr by policy until the lifecycle design lands
// — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/Enhancements/commands.rc"
//     Enhancements --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/Enhancements/Core.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDKMore/Enhancements"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "Core.h"
#include "..\..\Shared\Core\DbpPluginAbi.h"

#include "Enhancements_descriptor.inc"
#include "Enhancements_c_wrappers.inc"
