// SpritesDescriptor.cpp — v1 C-ABI surface for the Sprites plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Sprites.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Sprites/Sprites.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE, HINSTANCE) needs the instance
// and Image-module handles from the legacy path, so onLoad/onUnload are
// nullptr by design until the lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Sprites/Sprites.rc"
//     Sprites --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Sprites/CSpritesC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Sprites"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CSpritesC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Sprites_descriptor.inc"
#include "Sprites_c_wrappers.inc"
