// FTPDescriptor.cpp — v1 C-ABI surface for the FTP plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and FTP.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/FTP/FTP.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/FTP/FTP.rc"
//     FTP --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/FTP/CFTPC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/FTP"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

// Mirror CFTPC.cpp macro hygiene BEFORE the plugin header: it undefines
// DeleteFile to keep the export literal, so declarations here must bind
// the same literal spelling the plugin defines (the generated wrappers
// repeat the undef defensively).
#undef DeleteFile

#include "CFTPC.h"
#include "..\Core\DbpPluginAbi.h"

#include "FTP_descriptor.inc"
#include "FTP_c_wrappers.inc"
