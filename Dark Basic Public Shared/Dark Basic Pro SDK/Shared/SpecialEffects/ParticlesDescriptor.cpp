// ParticlesDescriptor.cpp — v1 C-ABI surface for the Particles plugin.
//
// Additive migration step: the legacy mangled exports, Constructor /
// Destructor handshake, and Particles.rc string table are untouched. This
// TU contributes exactly three undecorated exports plus a read-only command
// descriptor generated from DarkSDK/Particles/Particles.rc.
//
// NOTE: this plugin's Constructor(HINSTANCE, HINSTANCE) needs instance
// handles from the legacy path, so onLoad/onUnload are nullptr by design
// until the lifecycle design lands — not by omission.
//
// To regenerate:
//   python tools/plugin-migrate/migrate_rc_to_descriptor.py
//     "Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Particles/Particles.rc"
//     Particles --impl-header
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/SpecialEffects/CParticleC.h"
//     --out-dir
//     "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/SpecialEffects"
//
// NOTE: includes use relative paths because the space-containing absolute
// include dirs of this target are split by the legacy CMake helpers.
#include <windows.h>

#include "CParticleC.h"
#include "..\Core\DbpPluginAbi.h"

#include "Particles_descriptor.inc"
#include "Particles_c_wrappers.inc"
