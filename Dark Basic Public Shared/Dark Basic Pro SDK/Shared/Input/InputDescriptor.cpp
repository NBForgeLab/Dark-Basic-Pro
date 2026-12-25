// InputDescriptor.cpp — v1 C-ABI surface for the Input plugin.
//
// Additive migration step: the legacy mangled exports and Input.rc string
// table are untouched. This TU contributes exactly three undecorated
// exports plus a read-only command descriptor generated from
// DarkSDK/Input/Input.rc.
//
// NOTE: this plugin has a bespoke Constructor(HINSTANCE) (like Text) that
// needs instance state from the legacy path, so onLoad/onUnload are
// nullptr by design until the lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Input/Input.rc"
//     Input --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Input/CInputC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Input"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CInputC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Input_descriptor.inc"
#include "Input_c_wrappers.inc"
