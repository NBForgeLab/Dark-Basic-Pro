#!/usr/bin/env python3
"""Verify every decorated command name in ALL DarkSDK & DarkSDKMore .rc string
tables exists as an actual export of the plugin DLL that embeds it (x64 ABI
consistency).

Usage:
    python tools/rc-audit/verify_all_rc_exports.py [--bin-dir DIR]
Exit code 1 when any .rc name is missing from its DLL's exports.
"""
import argparse
import re
import sys
from pathlib import Path

import pefile

REPO_ROOT = Path(__file__).resolve().parents[2]
SDK_ROOT = REPO_ROOT / "Dark Basic Public Shared" / "Dark Basic Pro SDK"
SDK_DIR = SDK_ROOT / "DarkSDK"
SDK_MORE_DIR = SDK_ROOT / "DarkSDKMore"
SHARED_DIR = SDK_ROOT / "Shared"
DEFAULT_BIN_DIR = REPO_ROOT / "build_x64" / "bin" / "Debug" / "plugins"

# Matches decorated MSVC C++ export names in string-table entries, including
# zero-arg (@@YAXXZ), pointer-sized (@@YA_K...), and malformed entries missing
# the leading '?'.
MANGLED_RE = re.compile(r"\??[A-Za-z_][A-Za-z0-9_]*@@[A-Za-z0-9_@]+")

# (parent_dir_name, rc_filename_lower) -> CMakeLists.txt path relative to SDK_ROOT.
EXPLICIT_CMAKE = {
    ("bullet", "script1.rc"): "Shared/Bullet/CMakeLists.txt",
    ("multiplayerplus", "script1.rc"): "Shared/MultiplayerPlus/CMakeLists.txt",
    ("darkai", "stringtable.rc"): "DarkSDKMore/DarkAI/CMakeLists.txt",
    ("blitzterrain", "resource.rc"): "DarkSDKMore/BlitzTerrain/CMakeLists.txt",
    ("enhancements", "commands.rc"): "DarkSDKMore/Enhancements/CMakeLists.txt",
    ("darklights", "lightmapper.rc"): "DarkSDKMore/DarkLIGHTS/CMakeLists.txt",
    ("gamefx", "gamefx.rc"): "Shared/GameFX/CMakeLists.txt",
}

# .rc stem -> Shared/<dir> when the names differ.
ALIAS = {
    "DBDLLCore": "Core",
    "ObjectsPlus": "Objects",
    "FilePlus": "File",
    "AdvancedMatrix": "EnhancedMatrix",
    "Particles": "SpecialEffects",
}
# Tables with no built CMake target (legacy/vendored/dormant).
SKIP = {
    "setupdemo.rc",
    "multiplayer.rc",
}


def read_rc_text(rc: Path) -> str:
    try:
        return rc.read_text(encoding="utf-8-sig")
    except UnicodeDecodeError:
        return rc.read_text(encoding="cp1252")


def dll_for_rc(rc: Path, bin_dir: Path):
    fname = rc.name.lower()
    parent = rc.parent.name.lower()
    if fname in SKIP:
        return None, "no active CMake target"
    if (parent, fname) in EXPLICIT_CMAKE:
        cmake = SDK_ROOT / EXPLICIT_CMAKE[(parent, fname)]
    else:
        cmake = SHARED_DIR / ALIAS.get(rc.stem, rc.stem) / "CMakeLists.txt"
    if not cmake.exists():
        return None, f"no CMakeLists.txt ({cmake.relative_to(SDK_ROOT)})"
    m = re.search(r'OUTPUT_NAME\s+"([^"]+)"', cmake.read_text(errors="replace"))
    if not m:
        return None, f"no OUTPUT_NAME in {cmake.relative_to(SDK_ROOT)}"
    return bin_dir / (m.group(1) + ".dll"), ""


def rc_names(rc: Path) -> list[str]:
    names: set[str] = set()
    for raw in read_rc_text(rc).splitlines():
        s = raw.strip()
        if not s or s.startswith("//") or s.startswith("#") or '"' not in raw:
            continue
        for payload in re.findall(r'"([^"\n]*%[^"\n]*)"', raw):
            parts = payload.split("%")
            if len(parts) < 3:
                continue
            sym = parts[2].strip()
            if "@@" in sym and MANGLED_RE.fullmatch(sym):
                names.add(sym)
    return sorted(names)


def dll_exports(dll: Path) -> set[str]:
    pe = pefile.PE(str(dll), fast_load=True)
    pe.parse_data_directories(
        directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]]
    )
    names: set[str] = set()
    if hasattr(pe, "DIRECTORY_ENTRY_EXPORT"):
        for e in pe.DIRECTORY_ENTRY_EXPORT.symbols:
            if e.name:
                names.add(e.name.decode(errors="replace"))
    return names


def iter_rc_files() -> list[Path]:
    found = []
    for base in (SDK_DIR, SDK_MORE_DIR):
        if base.exists():
            for p in base.rglob("*"):
                if p.is_file() and p.suffix.lower() == ".rc":
                    found.append(p)
    return sorted(found)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--bin-dir",
        type=Path,
        default=DEFAULT_BIN_DIR,
        help="directory containing built plugin DLLs",
    )
    args = parser.parse_args(argv)

    total_missing = 0
    for rc in iter_rc_files():
        names = rc_names(rc)
        if not names:
            continue
        rel = rc.relative_to(SDK_ROOT)
        dll, reason = dll_for_rc(rc, args.bin_dir)
        if dll is None:
            print(f"-- SKIP {rel}: {reason}")
            continue
        if not dll.exists():
            print(f"-- SKIP {rel}: DLL not built ({dll.name})")
            continue
        exp = dll_exports(dll)
        missing = sorted(n for n in names if n not in exp)
        state = "OK " if not missing else "BAD"
        print(f"{state} {str(rel):44} rc={len(names):3} dll={len(exp):4} "
              f"missing={len(missing)}")
        for n in missing:
            print(f"      MISSING {n}")
        total_missing += len(missing)
    print(f"\nTOTAL missing across ALL audited rc: {total_missing}")
    return 1 if total_missing else 0


if __name__ == "__main__":
    sys.exit(main())
