// ImageDescriptor.cpp — v1 C-ABI surface for the Image plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Image.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Image/Image.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE) needs an instance handle from
// the legacy path, so onLoad/onUnload are nullptr by design until the
// lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Image/Image.rc"
//     Image --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Image/CImageC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Image"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CImageC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Image_descriptor.inc"
#include "Image_c_wrappers.inc"
