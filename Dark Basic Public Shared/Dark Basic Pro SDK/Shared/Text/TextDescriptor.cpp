// TextDescriptor.cpp — v1 C-ABI surface for the Text plugin.
//
// Additive migration step: the legacy mangled exports and Text.rc string
// table are untouched. This TU contributes exactly three undecorated
// exports plus a read-only command descriptor generated from
// DarkSDK/Text/Text.rc.
//
// NOTE: this plugin has no plain Constructor — its lifecycle entry points
// are TextConstructor(HINSTANCE)/TextDestructor(void), which need the GFX
// handle and stay on the legacy path until the lifecycle design lands.
// onLoad/onUnload are therefore nullptr by design, not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Text/Text.rc"
//     Text --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Text/CTextC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Text"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CTextC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Text_descriptor.inc"
#include "Text_c_wrappers.inc"
