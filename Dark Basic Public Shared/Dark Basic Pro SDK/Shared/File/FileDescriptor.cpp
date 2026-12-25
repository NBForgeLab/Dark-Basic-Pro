// FileDescriptor.cpp — v1 C-ABI surface for the File plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and File.rc string table are untouched. This TU
// contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/File/File.rc.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/File/File.rc"
//     File --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/File/cfilec.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/File"
//
// NOTE: includes use the same relative-path convention as CFileC.cpp
// (.\..\core\...) because the space-containing absolute include dirs of
// this target are split by the legacy CMake helpers (see build diagnostics).
#include <windows.h>

#include "cfilec.h"
#include "..\Core\DbpPluginAbi.h"

#include "File_descriptor.inc"
#include "File_c_wrappers.inc"
