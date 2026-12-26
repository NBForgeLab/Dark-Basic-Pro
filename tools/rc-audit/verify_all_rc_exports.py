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
    ("ode", "ode.rc"): "Shared/ODE/CMakeLists.txt",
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
    out_name = m.group(1)
    if "${BULLET_OUTPUT_NAME}" in out_name:
        out_name = "DBProBulletDebug"
    return bin_dir / (out_name + ".dll"), ""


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


TRUNC_MANGLED_TYPES = {"D", "E", "F", "G", "H", "I", "J", "K"}


def _parse_msvc_sig(sym: str):
    """Return (ret_code, [param_codes]) for an MSVC x64 mangled function."""
    m = re.search(r"@@(?:Y[AGIJ]|QEAA|SEAA|AEAA)(.+)Z$", sym)
    if not m:
        return None
    s = m.group(1)
    backrefs: list[str] = []

    def parse_type(i: int):
        if i >= len(s):
            return None, i
        c = s[i]
        if c == "_":
            return s[i : i + 2], i + 2
        if c in "XDEFGHIJKMNO":
            return c, i + 1
        if c in "PQRS":
            start = i
            j = i + 1
            if j < len(s) and s[j] == "6":
                j += 1
                while j < len(s) and s[j] not in ("Z", "@"):
                    j += 1
                end = j + 1
                tok = s[start:end]
                backrefs.append(tok)
                return tok, end
            if j < len(s) and s[j] == "E":
                j += 1
            if j < len(s) and s[j] in "ABCD":
                j += 1
            _, k = parse_type(j)
            tok = s[start:k]
            backrefs.append(tok)
            return tok, k
        if c in "UVT":
            end = s.find("@@", i)
            if end == -1:
                return s[i:], len(s)
            tok = s[i : end + 2]
            backrefs.append(tok)
            return tok, end + 2
        if c.isdigit():
            idx = int(c)
            return (backrefs[idx] if idx < len(backrefs) else f"BR{idx}"), i + 1
        return c, i + 1

    ret, i = parse_type(0)
    if i < len(s) and s[i] == "X":
        return ret, []
    params: list[str] = []
    while i < len(s) and s[i] != "@":
        p, i2 = parse_type(i)
        if i2 == i:
            break
        params.append(p)
        i = i2
    return ret, params


def rc_string_truncations(rc: Path) -> list[str]:
    """Flag any command whose 'S' string slot maps to an 8/16/32-bit C++ type."""
    issues: list[str] = []
    for raw in read_rc_text(rc).splitlines():
        s = raw.strip()
        if not s or s.startswith("//") or s.startswith("#") or '"' not in raw:
            continue
        for payload in re.findall(r'"([^"\n]*%[^"\n]*)"', raw):
            parts = payload.split("%")
            if len(parts) < 3:
                continue
            cmd, sig, sym = parts[0], parts[1], parts[2].strip()
            if not sym.startswith("?") or "@@" not in sym:
                continue
            parsed = _parse_msvc_sig(sym)
            if not parsed:
                continue
            ret, params = parsed
            sig_chars = [c for c in sig if c.isalpha()]
            if cmd.endswith("[") and sig_chars:
                ret_code, arg_codes = sig_chars[0], sig_chars[1:]
            else:
                ret_code, arg_codes = None, sig_chars
            p_args = params
            if ret_code == "S":
                if ret in TRUNC_MANGLED_TYPES:
                    issues.append(f"{cmd} ({sig}) {sym}: return S -> {ret}")
                if len(p_args) == len(arg_codes) + 1:
                    if p_args[0] in TRUNC_MANGLED_TYPES:
                        issues.append(f"{cmd} ({sig}) {sym}: oldDestStr -> {p_args[0]}")
                    p_args = p_args[1:]
            if len(p_args) != len(arg_codes):
                continue
            for idx, (lc, pm) in enumerate(zip(arg_codes, p_args)):
                if lc == "S" and pm in TRUNC_MANGLED_TYPES:
                    issues.append(f"{cmd} ({sig}) {sym}: arg[{idx}] S -> {pm}")
    return issues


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
    ode_rc = SHARED_DIR / "ODE" / "ODE.rc"
    if ode_rc.exists():
        found.append(ode_rc)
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
    total_trunc = 0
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
        trunc = rc_string_truncations(rc)
        state = "OK " if (not missing and not trunc) else "BAD"
        print(f"{state} {str(rel):44} rc={len(names):3} dll={len(exp):4} "
              f"missing={len(missing)} str_trunc={len(trunc)}")
        for n in missing:
            print(f"      MISSING {n}")
        for t in trunc:
            print(f"      STR_TRUNC {t}")
        total_missing += len(missing)
        total_trunc += len(trunc)
    print(f"\nTOTAL missing across ALL audited rc: {total_missing} (str_trunc: {total_trunc})")
    return 1 if (total_missing or total_trunc) else 0


if __name__ == "__main__":
    sys.exit(main())
