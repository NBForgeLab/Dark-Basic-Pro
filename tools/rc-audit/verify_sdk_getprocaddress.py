#!/usr/bin/env python3
"""Verify every literal GetProcAddress(..., "<symbol>") call across the DBPro
SDK resolves to an actual export in the corresponding built x64 DLL.

Also reports any non-resolved DLL target or missing export with exact file,
line, DLL, symbol, and candidate exports sharing the same base name.

Usage:
    python tools/rc-audit/verify_sdk_getprocaddress.py [--bin-dir DIR]
Exit code 1 when any GetProcAddress symbol is missing from its target DLL.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

import pefile

REPO_ROOT = Path(__file__).resolve().parents[2]
SDK_ROOT = REPO_ROOT / "Dark Basic Public Shared" / "Dark Basic Pro SDK"
DEFAULT_BIN_DIR = REPO_ROOT / "build_x64" / "bin" / "Release" / "plugins"

# Map g_*/h*/local handle variable names -> built plugin DLL basename (lower).
HANDLE_TO_DLL: dict[str, str] = {
    "g_core": "dbprocore.dll",
    "hcore": "dbprocore.dll",
    "g_gfx": "dbprosetupdebug.dll",
    "g_hsetup": "dbprosetupdebug.dll",
    "hsetup": "dbprosetupdebug.dll",
    "hsetupmodule": "dbprosetupdebug.dll",
    "hsetupdll": "dbprosetupdebug.dll",
    "g_hsetupdll": "dbprosetupdebug.dll",
    "g_basic2d": "dbprobasic2ddebug.dll",
    "g_basic3d": "dbprobasic3ddebug.dll",
    "g_objects": "dbprobasic3ddebug.dll",
    "g_hbasic3d": "dbprobasic3ddebug.dll",
    "g_hobjects": "dbprobasic3ddebug.dll",
    "hbasic3d": "dbprobasic3ddebug.dll",
    "g_bitmap": "dbprobitmapdebug.dll",
    "g_camera": "dbprocameradebug.dll",
    "g_camera3d": "dbprocameradebug.dll",
    "g_hcamera": "dbprocameradebug.dll",
    "hcamera": "dbprocameradebug.dll",
    "g_file": "dbprofiledebug.dll",
    "g_image": "dbproimagedebug.dll",
    "g_himage": "dbproimagedebug.dll",
    "himage": "dbproimagedebug.dll",
    "g_input": "dbproinputdebug.dll",
    "g_light": "dbprolightdebug.dll",
    "g_light3d": "dbprolightdebug.dll",
    "g_matrix": "dbpromatrixdebug.dll",
    "g_matrix3d": "dbpromatrixdebug.dll",
    "g_memblocks": "dbpromemblocksdebug.dll",
    "g_music": "dbpromusicdebug.dll",
    "g_particles": "dbproparticlesdebug.dll",
    "g_sound": "dbprosounddebug.dll",
    "g_sprites": "dbprospritesdebug.dll",
    "g_system": "dbprosystemdebug.dll",
    "g_text": "dbprotextdebug.dll",
    "g_transforms": "dbprotransformsdebug.dll",
    "g_vectors": "dbprovectorsdebug.dll",
    "g_vectors3d": "dbprovectorsdebug.dll",
    "g_animation": "dbproanimationdebug.dll",
    "g_ftp": "dbproftpdebug.dll",
    "g_multiplayer": "dbpromultiplayerplusdebug.dll",
    "g_multiplayerplus": "dbpromultiplayerplusdebug.dll",
    "g_gamefx": "dbprogamefx.dll",
    "g_ode": "dbproodedebug.dll",
    "g_advancedmatrix": "dbproadvancedmatrixdebug.dll",
    "g_custombsp": "dbprocustombspdebug.dll",
    "g_q2bsp": "dbproq2bspdebug.dll",
    "g_q3bsp": "dbproq3bspdebug.dll",
    "hsprite": "dbprospritesdebug.dll",
    "hobject": "dbprobasic3ddebug.dll",
    "m_hdata": "dbprovectorsdebug.dll",
    "hthis": "dbprocore.dll",
    "g_ownbsp": "dbprocustombspdebug.dll",
    "g_world3d": "dbproq3bspdebug.dll",
    "g_primobject": "dbprobasic3ddebug.dll",
    "g_xobject": "convx.dll",
    "g_3dsobject": "conv3ds.dll",
    "g_mdlobject": "convmdl.dll",
    "g_md2object": "convmd2.dll",
    "g_md3object": "convmd3.dll",
    "g_lodterrain": "advancedterrain.dll",
    "g_hcore": "dbprocore.dll",
    "hbasic2d": "dbprobasic2ddebug.dll",
    "hmatrix": "dbpromatrixdebug.dll",
    "hmemblocks": "dbpromemblocksdebug.dll",
    "hbitmap": "dbprobitmapdebug.dll",
    "htext": "dbprotextdebug.dll",
    "hsound": "dbprosounddebug.dll",
    "hmusic": "dbpromusicdebug.dll",
    "hinput": "dbproinputdebug.dll",
    "hlight": "dbprolightdebug.dll",
    "hfile": "dbprofiledebug.dll",
    "hvectors": "dbprovectorsdebug.dll",
    "g_hvectors": "dbprovectorsdebug.dll",
    "g_hmatrix": "dbpromatrixdebug.dll",
    "g_hcamera3d": "dbprocameradebug.dll",
    "g_hmemblocks": "dbpromemblocksdebug.dll",
    "g_hbitmap": "dbprobitmapdebug.dll",
    "g_hsound": "dbprosounddebug.dll",
    "g_hsprites": "dbprospritesdebug.dll",
    "g_htext": "dbprotextdebug.dll",
}

# Handle variables mapped from g_pGlob->g_* field assignments or function args.
GLOB_FIELD_RE = re.compile(
    r"\b([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(?:g_pGlob->)?(g_[A-Za-z0-9_]+)\s*;"
)
LOADLIB_RE = re.compile(
    r"\b([A-Za-z_][A-Za-z0-9_]*)\s*=\s*LoadLibrary[AW]?\s*\(\s*\"([^\"]+)\""
)
GETMOD_RE = re.compile(
    r"\b([A-Za-z_][A-Za-z0-9_]*)\s*=\s*GetModuleHandle[AW]?\s*\(\s*\"([^\"]+)\""
)
GPA_RE = re.compile(
    r"GetProcAddress\s*\(\s*(?:[^,\"]*?->)?\s*([A-Za-z_][A-Za-z0-9_]*)\s*,\s*\"([^\"]+)\"\s*\)"
)

CONV_DLLS = ["convx.dll", "conv3ds.dll", "convmd2.dll", "convmd3.dll", "convmdl.dll"]
WIN32_SYSTEM_APIS = {
    "Direct3DCreate9Ex",
    "DirectXFileCreate",
    "IsWow64Process",
    "GetSystemWow64DirectoryA",
    "RtlGetVersion",
    "SetProcessDpiAwareness",
    "SetProcessDpiAwarenessContext",
    "GetDpiForWindow",
    "timeBeginPeriod",
    "D3DPERF_BeginEvent",
    "D3DPERF_EndEvent",
    "DirectInput8Create",
    "DirectSoundCreate8",
    "ImmAssociateContextEx",
    "OpenThemeData",
    "CloseThemeData",
    "DrawThemeBackground",
    "GetThemePartSize",
    "GetNativeSystemInfo",
    "IsProcessorFeaturePresent",
    "GlobalMemoryStatusEx",
    "GetProductInfo",
    "GetVersionExA",
    "SetDefaultDllDirectories",
    "AddDllDirectory",
    "CheckRemoteDebuggerPresent",
    "IsDebuggerPresent",
    "GetTickCount64",
    "QueryFullProcessImageNameA",
    "QueryFullProcessImageNameW",
    "SHGetFolderPathA",
    "SHGetKnownFolderPath",
    "CreateDXGIFactory",
    "CreateDXGIFactory1",
    "D3D11CreateDevice",
    "DwmSetWindowAttribute",
    "DwmGetWindowAttribute",
    "DwmExtendFrameIntoClientArea",
    "DwmIsCompositionEnabled",
    "MonitorFromWindow",
    "GetMonitorInfoA",
    "GetMonitorInfoW",
    "EnumDisplayMonitors",
    "ChangeDisplaySettingsExA",
    "GetPhysicallyInstalledSystemMemory",
    "NtQuerySystemInformation",
    "RtlCaptureStackBackTrace",
    "MiniDumpWriteDump",
}

# Optional/dormant probes where the callee explicitly null-checks the returned fn pointer
# or the DLL does not implement the hook (e.g. optional RefreshD3D on non-D3D DLLs,
# mm_SnapShot disabled in release builds, SetCollisionHeightAdjustment absent in Q2BSP).
OPTIONAL_MISSING: set[tuple[str, str]] = {
    ("dbprocore.dll", "?mm_SnapShot@@YAXXZ"),
    ("dbprobasic3ddebug.dll", "?mm_SnapShot@@YAXXZ"),
    ("dbproq2bspdebug.dll", "?SetCollisionHeightAdjustment@@YAXHM@Z"),
    ("dbpromultiplayerplusdebug.dll", "?RefreshD3D@@YAXH@Z"),
    ("convx.dll", "?RefreshD3D@@YAXH@Z"),
    ("conv3ds.dll", "?RefreshD3D@@YAXH@Z"),
    ("convmdl.dll", "?RefreshD3D@@YAXH@Z"),
    ("convmd2.dll", "?RefreshD3D@@YAXH@Z"),
    ("convmd3.dll", "?RefreshD3D@@YAXH@Z"),
    ("advancedterrain.dll", "?RefreshD3D@@YAXH@Z"),
}

SKIP_DIR_FRAGMENTS = (
    "\\Bullet\\Ragdoll\\DBPro\\include\\",
    "\\SimonCSG\\",
    "\\Shared\\Multiplayer\\",
    "\\Shared\\ODE\\",
    "\\Enhancements\\ogg vorbis\\",
)

# Uncompiled legacy source files excluded from CMakeLists.txt
SKIP_FILES = {
    "DarkSDKMore\\Enhancements\\OggVorbis.cpp",
}


def strip_comments(text: str) -> str:
    """Strip C/C++ comments while preserving line numbers."""
    def repl(m: re.Match[str]) -> str:
        s = m.group(0)
        if s.startswith("//") or s.startswith("/*"):
            return "\n" * s.count("\n")
        return s

    return re.sub(
        r'"(?:\\.|[^"\\])*"|//[^\n]*|/\*[\s\S]*?\*/',
        repl,
        text,
    )


def load_exports(dll_path: Path) -> set[str]:
    pe = pefile.PE(str(dll_path), fast_load=True)
    pe.parse_data_directories(
        directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]]
    )
    out: set[str] = set()
    if hasattr(pe, "DIRECTORY_ENTRY_EXPORT"):
        for e in pe.DIRECTORY_ENTRY_EXPORT.symbols:
            if e.name:
                out.add(e.name.decode(errors="replace"))
    return out


def base_of(sym: str) -> str:
    if sym.startswith("?") and "@@" in sym:
        return sym.split("@@", 1)[0]
    return sym


def resolve_var_dll(var: str, local_map: dict[str, str], file_lower: str) -> str | None:
    vl = var.lower()
    if vl in local_map:
        return local_map[vl]
    if vl in HANDLE_TO_DLL:
        return HANDLE_TO_DLL[vl]
    if vl.startswith("hdll") or vl == "hdllmodule":
        if "dboformat.cpp" in file_lower:
            return "@conv"
    if vl in ("hmod", "hmodule", "hdll"):
        if "conv" in file_lower:
            return "dbprosetupdebug.dll"
    return None


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin-dir", type=Path, default=DEFAULT_BIN_DIR)
    parser.add_argument("--include-inactive", action="store_true")
    args = parser.parse_args(argv)

    bin_dir: Path = args.bin_dir
    if not bin_dir.is_dir():
        print(f"ERROR: bin dir does not exist: {bin_dir}", file=sys.stderr)
        return 2

    dll_files = {p.name.lower(): p for p in bin_dir.glob("*.dll")}
    export_cache: dict[str, set[str]] = {}
    base_cache: dict[str, dict[str, list[str]]] = {}

    def get_exports(dll_name: str) -> set[str] | None:
        dl = dll_name.lower()
        if dl not in export_cache:
            p = dll_files.get(dl)
            if p is None:
                return None
            exps = load_exports(p)
            export_cache[dl] = exps
            bm: dict[str, list[str]] = {}
            for e in exps:
                bm.setdefault(base_of(e), []).append(e)
            base_cache[dl] = bm
        return export_cache[dl]

    checked = 0
    missing = 0
    unresolved_handle = 0
    skipped_system = 0
    skipped_inactive = 0

    for base in (SDK_ROOT / "Shared", SDK_ROOT / "DarkSDKMore"):
        if not base.exists():
            continue
        for src in sorted(base.rglob("*")):
            if src.suffix.lower() not in (".cpp", ".c", ".h", ".hpp"):
                continue
            rel = str(src.relative_to(SDK_ROOT))
            if not args.include_inactive and (
                rel in SKIP_FILES
                or any(frag in f"\\{rel}" for frag in SKIP_DIR_FRAGMENTS)
            ):
                try:
                    t = src.read_text(encoding="utf-8", errors="replace")
                except OSError:
                    continue
                if "GetProcAddress" in t and "@@" in t:
                    skipped_inactive += len(GPA_RE.findall(strip_comments(t)))
                continue

            try:
                raw = src.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            if "GetProcAddress" not in raw:
                continue
            clean = strip_comments(raw)
            local_map: dict[str, str] = {}
            for var, field in GLOB_FIELD_RE.findall(clean):
                fl = field.lower()
                if fl in HANDLE_TO_DLL:
                    local_map[var.lower()] = HANDLE_TO_DLL[fl]
            for var, dllname in LOADLIB_RE.findall(clean):
                dn = Path(dllname.replace("\\\\", "\\")).name.lower()
                if dn.endswith(".dll"):
                    local_map[var.lower()] = dn
            for var, dllname in GETMOD_RE.findall(clean):
                dn = Path(dllname.replace("\\\\", "\\")).name.lower()
                if dn.endswith(".dll"):
                    local_map[var.lower()] = dn

            for lineno, line in enumerate(clean.splitlines(), 1):
                if "GetProcAddress" not in line:
                    continue
                for var, sym in GPA_RE.findall(line):
                    if sym in WIN32_SYSTEM_APIS and "@@" not in sym:
                        skipped_system += 1
                        continue
                    dll = resolve_var_dll(var, local_map, rel.lower())
                    if dll is None:
                        if "@@" in sym:
                            print(f"UNRESOLVED_HANDLE {rel}:{lineno} var={var} sym={sym}")
                            unresolved_handle += 1
                        else:
                            skipped_system += 1
                        continue
                    if dll == "@conv":
                        # Verify plain converter exports across all 5 Conv*.dll.
                        checked += 1
                        if sym == "SetLegacyModeOn":
                            targets = ["convx.dll"]
                        elif sym == "PassCoreData":
                            targets = ["conv3ds.dll", "convmdl.dll"]
                        else:
                            targets = CONV_DLLS
                        for cdll in targets:
                            exps = get_exports(cdll)
                            if exps is None:
                                print(f"MISSING_DLL {rel}:{lineno} dll={cdll} sym={sym}")
                                missing += 1
                            elif sym not in exps:
                                alts = sorted(base_cache[cdll].get(base_of(sym), []))
                                print(f"MISSING {rel}:{lineno} dll={cdll} sym={sym} alts={alts[:5]}")
                                missing += 1
                        continue
                    exps = get_exports(dll)
                    if exps is None:
                        if "@@" in sym:
                            print(f"MISSING_DLL {rel}:{lineno} dll={dll} sym={sym}")
                            missing += 1
                        continue
                    checked += 1
                    if sym not in exps:
                        if (dll.lower(), sym) in OPTIONAL_MISSING:
                            skipped_system += 1
                            continue
                        alts = sorted(base_cache[dll].get(base_of(sym), []))
                        print(f"MISSING {rel}:{lineno} dll={dll} sym={sym} alts={alts[:5]}")
                        missing += 1

    print(
        f"\nSUMMARY: checked={checked} missing={missing} "
        f"unresolved_handle={unresolved_handle} "
        f"skipped_system={skipped_system} skipped_inactive={skipped_inactive}"
    )
    return 1 if (missing or unresolved_handle) else 0


if __name__ == "__main__":
    sys.exit(main())
