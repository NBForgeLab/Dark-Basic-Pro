// MusicDescriptor.cpp — v1 C-ABI surface for the Music plugin.
//
// Additive migration step: the legacy mangled exports and Music.rc string
// table are untouched. This TU contributes exactly three undecorated
// exports plus a read-only command descriptor generated from
// DarkSDK/Music/Music.rc.
//
// NOTE: this plugin has a bespoke Constructor(HWND) (like Text/Input) that
// needs a window handle from the legacy path, so onLoad/onUnload are
// nullptr by design until the lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Music/Music.rc"
//     Music --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Music/CMusicC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Music"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CMusicC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Music_descriptor.inc"
#include "Music_c_wrappers.inc"
