#!/usr/bin/env python3
"""Migrate a legacy DBPro `.rc` command table to a v1 C-ABI descriptor.

Reads lines of the historical form (see File.rc, parsed by
CInstructionTable::TurnStringIntoCommand):

    CLOSE FILE%L%?CloseFile@@YAXH@Z%File Number
    FILE EXIST[%LS%?FileExist@@YAH_K@Z%Filename

and emits two include files that live INSIDE the plugin (so the generated
wrappers call the plugin's own C++ functions by their plain names — no
mangled spelling ever leaves the DLL):

    <Plugin>_descriptor.inc   — DbpCommandDesc[] rows
    <Plugin>_c_wrappers.inc   — per-command DbpInvokeFn forwarders plus the
                                three Dbp_* entry points

Usage:
    python migrate_rc_to_descriptor.py --self-test
    python migrate_rc_to_descriptor.py File.rc File [--out-dir DIR]
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path

# DBPro compact signature letter -> (DbpType enumerator, DbpValue accessor).
# Mirrors the cFirstParamChar switch in InstructionTable::TurnStringIntoCommand.
TYPE_MAP: dict[str, tuple[str, str]] = {
    "L": ("kDbpInt32", "i32"),
    "F": ("kDbpFloat32", "f32"),
    "S": ("kDbpString", "str"),
    "B": ("kDbpBool32", "b32"),
    "Y": ("kDbpInt8", "i8"),
    "W": ("kDbpInt16", "i16"),
    "D": ("kDbpUInt32", "u32"),
    "O": ("kDbpFloat64", "f64"),
    "R": ("kDbpInt64", "i64"),
    # H: opaque 64-bit array handle (DbpArrayHandle / kDbpArrayHandle).
    "H": ("kDbpArrayHandle", "arr"),
    # X: untyped 64-bit slot (DbpAnyValue / kDbpAny, no width truncation).
    "X": ("kDbpAny", "any"),
}

# "KEYWORD[%SIG%?mangled[%help]" — help is optional.
LINE_RE = re.compile(
    r"^(?P<keyword>[^%?\"]+?)"
    r"%{1,2}(?P<sig>[^%?]*?)%{1,2}"
    r"\?(?P<mangled>[^?%\"]+?)"
    r"(?:%(?P<help>[^\"]*))?$"
)


@dataclass
class Command:
    keyword: str
    param_sig: str  # user-syntax letters (out-slots kept for the backend)
    return_type: str  # DbpType enumerator
    return_letter: str  # original letter, "" when void
    by_ref_out: bool  # '*' form: result flows through an out-param
    star_index: int  # position of the starred letter in param_sig, else -1
    mangled: str  # legacy reference only, kept as a comment
    base_name: str  # demangled C++ function name for the wrapper call
    call_name: str  # base_name resolved against declared impl names (A-strip)
    ident: str  # unique C identifier for the wrapper (deduplicated)
    flags: int  # 1 when by_ref_out (kDbpFlagByRefOut), else 0
    help_text: str
    is_expression: bool
    # Winning overload (param texts, return kind, return text) picked in
    # convert; when set it drives arity, per-slot shaping, return
    # conversion, and forward declarations downstream.
    resolved_overload: tuple[list[str], str, str] | None = None


def resolve_call_name(base: str, declared: set[str]) -> str:
    """Resolve a .rc base name to the actually-declared implementation name.

    Legacy tables spell Win32-colliding commands with an 'A' suffix
    (CopyFileA) while the sources declare the plain name (CopyFile, mapped
    to CopyFileA by the _MBCS build). Prefer an exact declaration match;
    otherwise accept the A-stripped form when declared; else return the base
    unchanged so the C++ compiler reports the mismatch visibly.
    """
    if base in declared:
        return base
    if base.endswith("A") and base[:-1] in declared:
        return base[:-1]
    return base


def collect_declared_names(header_text: str) -> set[str]:
    """Collect function names declared in an impl header (cfilec.h style)."""
    names: set[str] = set()
    for match in re.finditer(
        r"^\s*(?:DARKSDK\s+)?(?:static\s+)?[\w:\<\>]+\s+(\w+)\s*\(",
        header_text,
        re.MULTILINE,
    ):
        names.add(match.group(1))
    return names


def collect_arities(header_text: str) -> dict[str, list[int]]:
    """Map declared function name -> sorted parameter counts.

    Overloaded callees (CALL DLL has one entry per arity in the .rc) keep
    every count; call shaping selects the entry matching the true slot
    count. `void` / empty parameter lists count as 0.
    """
    full: dict[str, list[int]] = {}
    for match in re.finditer(
        r"^\s*(?:DARKSDK\s+)?(?:static\s+)?[\w:\<\>\* ]+?\s+(\w+)\s*\(([^;]*?)\)\s*;",
        header_text,
        re.MULTILINE,
    ):
        name, params = match.group(1), match.group(2).strip()
        argc = 0 if params in ("", "void") else params.count(",") + 1
        full.setdefault(name, [])
        if argc not in full[name]:
            full[name].append(argc)
    for counts in full.values():
        counts.sort()
    return full


# Declared return-type token -> width class for narrowing casts.
def _ret_kind(decl_type: str) -> str:
    token = decl_type.replace("const", " ").strip()
    if token.endswith("*"):
        return "charptr" if token[:-1].strip().split()[-1:] in (
            ["char"], ["CHAR"], ["TCHAR"]) else "ptr64"
    word = token.split()[-1] if token.split() else ""
    return {
        "void": "void",
        "int": "i32",
        "BOOL": "i32",
        "LONG": "i32",
        "DWORD": "u32",
        "UINT": "u32",
        "float": "f32",
        "double": "f64",
        "char": "i8",
        "short": "i16",
        "INT": "i32",
        "int32_t": "i32",
        "uint32_t": "u32",
        "int64_t": "i64",
        "uint64_t": "uword",
        "DWORD_PTR": "uword",
        "SIZE_T": "uword",
        "UINT_PTR": "uword",
        "LPSTR": "ptr64",
        "LPCSTR": "ptr64",
        "LPVOID": "ptr64",
        "LPBYTE": "ptr64",
        "HANDLE": "ptr64",
        "HINSTANCE": "ptr64",
        "HWND": "ptr64",
    }.get(word, "unknown")


def _split_params(params: str) -> list[str]:
    """Split a C parameter list on top-level commas (function pointers kept)."""
    parts: list[str] = []
    depth = 0
    current: list[str] = []
    for ch in params:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth = max(0, depth - 1)
        if ch == "," and depth == 0:
            parts.append("".join(current))
            current = []
        else:
            current.append(ch)
    tail = "".join(current).strip()
    if tail:
        parts.append(tail)
    return [p.strip() for p in parts if p.strip()]


def _param_texts(params: str) -> list[str]:
    """Strip parameter NAMES, keep the type texts of one parameter list."""
    texts = []
    for part in _split_params(params):
        # Block comments annotate unnamed params (`char* /*dwKey*/`):
        # strip them before parsing or the type comes out poisoned.
        piece = re.sub(r"/\*.*?\*/", "", part).strip()
        if "(" in piece or (" " not in piece and "[" not in piece):
            # Function pointer, or a bare type ("int", "char*").
            texts.append(piece)
            continue
        m = re.match(r"^(.+?)\s*([\*\[]*)\s*(\w+)(\s*\[[^\]]*\])?\s*$", piece)
        if m is not None:
            texts.append((m.group(1) + m.group(2)).strip())
        else:
            texts.append(piece)
    return texts


def collect_param_types(header_text: str) -> dict[str, list[str]]:
    """Map declared function name -> raw parameter type texts.

    `void`/empty lists map to []. First declaration wins, matching
    collect_signatures.
    """
    found: dict[str, list[str]] = {}
    for match in re.finditer(
        r"^\s*(?:DARKSDK\s+)?(?:static\s+)?([\w:\<\>\* ]+?)\s+(\w+)\s*\(([^;]*?)\)\s*;",
        header_text,
        re.MULTILINE,
    ):
        name, params = match.group(2), match.group(3).strip()
        if name in found:
            continue
        if params in ("", "void"):
            found[name] = []
        else:
            found[name] = _param_texts(params)
    return found


def collect_undefs(source_text: str) -> list[str]:
    """Collect `#undef NAME` identifiers from plugin sources, in order.

    A plugin that undefines a windows.h macro (FTP undefines DeleteFile to
    keep its export literal) binds that spelling; generated wrappers must
    replicate the undefs or the macro redirects the call elsewhere.
    """
    seen: list[str] = []
    for match in re.finditer(r"^\s*#\s*undef\s+(\w+)", source_text, re.MULTILINE):
        if match.group(1) not in seen:
            seen.append(match.group(1))
    return seen


def collect_overloads(
    header_text: str,
) -> dict[str, list[tuple[list[str], str, str]]]:
    """Map declared function name -> [(param texts, return kind, return text)].

    Every overload in declaration order (unlike collect_param_types, which
    keeps the first). Powers type-scored overload selection in convert; the
    original return spelling travels along for mangling-exact declarations.
    """
    found: dict[str, list[tuple[list[str], str, str]]] = {}
    for match in re.finditer(
        r"^\s*(?:DARKSDK\s+)?(?:static\s+)?([\w:\<\>\* ]+?)\s+(\w+)\s*\(([^;]*?)\)\s*;",
        header_text,
        re.MULTILINE,
    ):
        decl_type, name, params = (
            match.group(1),
            match.group(2),
            match.group(3).strip(),
        )
        texts = [] if params in ("", "void") else _param_texts(params)
        found.setdefault(name, []).append(
            (texts, _ret_kind(decl_type), _clean_ret(decl_type)))
    return found


def _pair_score(letter: str, impl: str) -> int:
    """Score one user letter against one impl parameter type (higher wins)."""
    if letter not in LETTER_INFO:
        return -1
    _, letter_width, letter_class = LETTER_INFO[letter]
    impl_class, impl_width, _ = _impl_info(impl)
    if letter == "S" and impl_class in ("uword", "ptr"):
        return 2
    if letter_class == "int" and impl_class == "int" and impl_width == letter_width:
        return 2
    if letter_class == "float" and impl_class == "float" and impl_width == letter_width:
        return 2
    if letter == "X":
        if impl_class in ("uword", "ptr"):
            return 2
        if impl_class == "int":
            return 1
    if letter == "H" and impl_class in ("uword", "ptr"):
        return 2
    if impl_class == "unknown":
        return 0
    return 1


def select_overload(
    cmd: Command, overloads: dict[str, list[tuple[list[str], str, str]]]
) -> tuple[list[str], str, str] | None:
    """Pick the overload whose parameter types best match the user letters.

    Hidden-dest slots (None) match anything without scoring; returns None
    when the header declares nothing for this callee (legacy dict path).
    The full (params, return-kind, return-text) triple is returned so
    shaping, return conversion, and forward declarations stay consistent.
    """
    options = overloads.get(cmd.call_name, [])
    if not options:
        return None
    letters = list(cmd.param_sig)
    if cmd.is_expression and cmd.return_letter == "S":
        slots: list[str | None] = [None] + letters
    else:
        slots = list(letters)
    best: tuple[list[str], str, str] | None = None
    best_key: tuple[int, int, int] | None = None
    for position, (params, kind, rettext) in enumerate(options):
        # Rank: exact arity fit first, then type score, then declaration
        # order. A zero-slot command must find its void overload even when
        # an int overload is declared first (BITMAP EXIST).
        fit = 0 if len(params) == len(slots) else 1
        score = 0
        for index, letter in enumerate(slots):
            if letter is None:
                continue
            if index >= len(params):
                score -= 1
                continue
            score += _pair_score(letter, params[index])
        key = (fit, -score, position)
        if best_key is None or key < best_key:
            best_key = key
            best = (params, kind, rettext)
    return best


def _iter_definitions(source_text: str):
    """Yield (return-type text, name, params text) for each C++ definition.

    A definition line carries no trailing semicolon and is followed by an
    opening brace (same line or Allman next line). Control statements and
    static (internal-linkage) definitions are never yielded: the former are
    not functions, the latter are invisible outside their TU (emitting a
    declaration for one would promise a link that fails).
    """
    lines = source_text.splitlines()
    for index, raw in enumerate(lines):
        line = raw.strip()
        if not line or line.endswith(";"):
            continue
        match = re.match(
            r"^([\w:\<\>\* ]+?)\s+(\w+)\s*\(([^;{}]*?)\)\s*(\{?)\s*(.*)$", line
        )
        if match is None:
            continue
        decl_type, name, params = match.group(1), match.group(2), match.group(3)
        if name in (
            "if", "for", "while", "switch", "return", "catch", "sizeof",
        ):
            continue
        if re.search(r"\bstatic\b", decl_type) is not None:
            continue
        has_brace = match.group(4) == "{"
        if not has_brace:
            following = lines[index + 1].strip() if index + 1 < len(lines) else ""
            if following != "{":
                continue
        yield decl_type, name, params


def collect_definitions(
    source_text: str,
) -> dict[str, list[tuple[list[str], str, str]]]:
    """Map defined function name -> [(param texts, return kind, return text)].

    Every overload is kept (unlike the first-wins header collectors) so
    overload scoring sees the full set.
    """
    found: dict[str, list[tuple[list[str], str, str]]] = {}
    for decl_type, name, params in _iter_definitions(source_text):
        if params.strip() in ("", "void"):
            entry: tuple[list[str], str, str] = (
                [], _ret_kind(decl_type), _clean_ret(decl_type))
        else:
            entry = (
                _param_texts(params), _ret_kind(decl_type),
                _clean_ret(decl_type))
        bucket = found.setdefault(name, [])
        if entry not in bucket:
            bucket.append(entry)
    return found


def _clean_ret(decl_type: str) -> str:
    """Strip storage noise for emission (DARKSDK/static/inline/virtual)."""
    clean = re.sub(r"\b(?:DARKSDK|DLLEXPORT|static|inline|virtual)\b", "", decl_type)
    return re.sub(r"\s+", " ", clean).strip()


def collect_signatures(header_text: str) -> dict[str, tuple[int, str]]:
    """Map declared function name -> (parameter count, return kind).

    First declaration wins (canonical overload). Return kinds: void, i32,
    u32, i8, i16, i64, u64, ptr64, f32, f64, or unknown.
    """
    sigs: dict[str, tuple[int, str]] = {}
    for match in re.finditer(
        r"^\s*(?:DARKSDK\s+)?(?:static\s+)?([\w:\<\>\* ]+?)\s+(\w+)\s*\(([^;]*?)\)\s*;",
        header_text,
        re.MULTILINE,
    ):
        decl_type, name, params = (
            match.group(1),
            match.group(2),
            match.group(3).strip(),
        )
        if name in sigs:
            continue
        if params in ("", "void"):
            argc = 0
        else:
            argc = params.count(",") + 1
        sigs[name] = (argc, _ret_kind(decl_type))
    return sigs


def build_call_args(
    cmd: Command,
    arities: dict[str, list[int]],
    param_types: dict[str, list[str]] | None = None,
) -> list[str]:
    """Build the wrapper's argument list for one command.

    The TRUE binary shape differs from user syntax in two legacy ways:
    string-returning `X$[...` expressions take a hidden destination slot
    FIRST (cf. Right(dest,src,val)), while surplus slots are dropped
    starred-first against the header arity (ReadByte's out-var goes, but
    ReadString's real dest stays). Each surviving slot is then shaped by
    the impl-header parameter type: char*/void* handles reinterpret, float
    values into integer slots travel as bit patterns, narrowing integers
    take an explicit cast. Missing slots pass a null literal — never an
    out-of-bounds args[] read.
    """
    param_types = param_types or {}
    letters = list(cmd.param_sig)
    # True slots: (letter|None for hidden dest, is_starred). Surplus slots
    # are dropped starred-first (ReadByte's out-var), matching the header
    # arity; exact fits keep everything (ReadString's dest is real).
    slots: list[tuple[str | None, bool]] = [
        (ch, cmd.by_ref_out and idx == cmd.star_index)
        for idx, ch in enumerate(letters)
    ]
    if cmd.is_expression and cmd.return_letter == "S":
        slots.insert(0, (None, False))
    argc = arities.get(cmd.call_name, [len(slots)])
    if not isinstance(argc, list):
        argc = [argc]
    if cmd.resolved_overload is not None:
        # Overload-aware path (set in convert): the chosen declaration's
        # own count is authoritative.
        resolved_params, _, _ = cmd.resolved_overload
        count = len(resolved_params)
    elif len(slots) in argc:
        count = len(slots)
    else:
        bigger = [o for o in argc if o >= len(slots)]
        count = min(bigger) if bigger else argc[0]
        if count != len(slots):
            unit = "slot" if count == 1 else "slots"
            print(
                f"  NOTE: {cmd.call_name} takes {count} {unit}, "
                f"descriptor has {len(slots)}; shaping to {count}",
                file=sys.stderr,
            )
    while len(slots) > count:
        starred = next(
            (i for i, (_, is_star) in enumerate(slots) if is_star), None
        )
        del slots[starred if starred is not None else len(slots) - 1]
    impl_params = param_types.get(cmd.call_name, [])
    if cmd.resolved_overload is not None:
        impl_params = cmd.resolved_overload[0]
    shaped: list[str] = []
    # Backend args[] holds user slots only; hidden dest forwards ctx->oldDestStr.
    impl0 = impl_params[0] if impl_params else None
    if cmd.is_expression and cmd.return_letter == "S" and not cmd.by_ref_out:
        if impl0 is not None and _impl_info(impl0)[0] == "ptr":
            hidden_dest = (
                f"reinterpret_cast<{_impl_info(impl0)[2]}>(ctx ? ctx->oldDestStr : 0)"
            )
        else:
            hidden_dest = "(ctx ? ctx->oldDestStr : 0)"
    else:
        hidden_dest = "0"
    user = 0
    for i in range(count):
        if i < len(slots) and slots[i][0] is not None:
            letter = slots[i][0]
            assert letter is not None
            impl = impl_params[i] if i < len(impl_params) else None
            shaped.append(shape_arg(cmd, user, letter, impl))
            user += 1
        else:
            shaped.append(hidden_dest if i == 0 else "0")
    return shaped


# Descriptor letter -> (DbpValue accessor, bit width, value class).
LETTER_INFO: dict[str, tuple[str, int, str]] = {
    "L": ("i32", 32, "int"),
    "F": ("f32", 32, "float"),
    "S": ("str", 64, "str"),
    "B": ("b32", 32, "int"),
    "Y": ("i8", 8, "int"),
    "W": ("i16", 16, "int"),
    "D": ("u32", 32, "int"),
    "O": ("f64", 64, "float"),
    "R": ("i64", 64, "int"),
    # X: untyped extra slot (CALL DLL variadics) — 64-bit word, no truncation.
    "X": ("any", 64, "any"),
    # H: array-handle slot — opaque 64-bit handle (DbpArrayHandle).
    "H": ("arr", 64, "arr"),
}


def _impl_info(decl_type: str) -> tuple[str, int, str]:
    """Classify an impl-header parameter type -> (class, width, cast name).

    Classes: int (plain integers), float (real numbers), uword (opaque
    integer words: DWORD_PTR/SIZE_T/uint64_t — assignment-compatible with
    64-bit handles), ptr (every pointer and opaque handle: char*/LPSTR/
    HANDLE/HWND — needs reinterpret from a handle), void, unknown.
    """
    text = decl_type.replace("const", " ").strip()
    if text.endswith("*"):
        return ("ptr", 64, text)
    word = text.split()[-1] if text.split() else ""
    table = {
        "void": ("void", 0, "void"),
        "int": ("int", 32, "int"),
        "INT": ("int", 32, "INT"),
        "BOOL": ("int", 32, "BOOL"),
        "LONG": ("int", 32, "LONG"),
        "DWORD": ("int", 32, "DWORD"),
        "UINT": ("int", 32, "UINT"),
        "float": ("float", 32, "float"),
        "double": ("float", 64, "double"),
        "char": ("int", 8, "char"),
        "short": ("int", 16, "short"),
        "int32_t": ("int", 32, "int32_t"),
        "uint32_t": ("int", 32, "uint32_t"),
        "int16_t": ("int", 16, "int16_t"),
        "int8_t": ("int", 8, "int8_t"),
        "int64_t": ("int", 64, "int64_t"),
        "uint64_t": ("uword", 64, "uint64_t"),
        "DWORD_PTR": ("uword", 64, "DWORD_PTR"),
        "SIZE_T": ("uword", 64, "SIZE_T"),
        "UINT_PTR": ("uword", 64, "UINT_PTR"),
        "LPSTR": ("ptr", 64, "LPSTR"),
        "LPCSTR": ("ptr", 64, "LPCSTR"),
        "LPVOID": ("ptr", 64, "LPVOID"),
        "LPBYTE": ("ptr", 64, "LPBYTE"),
        "HANDLE": ("ptr", 64, "HANDLE"),
        "HINSTANCE": ("ptr", 64, "HINSTANCE"),
        "HWND": ("ptr", 64, "HWND"),
    }
    if word in table:
        kind, width, _ = table[word]
        return (kind, width, text if kind in ("ptr",) else word)
    return ("unknown", 0, text)


def shape_arg(cmd: Command, index: int, letter: str, impl: str | None) -> str:
    """Render one call argument from a descriptor letter + impl type."""
    if letter not in LETTER_INFO:
        raise ValueError(
            f"unsupported descriptor letter {letter!r} in {cmd.keyword}"
        )
    accessor, letter_width, letter_class = LETTER_INFO[letter]
    value = f"args[{index}].as.{accessor}"
    if impl is None:
        return value
    impl_class, impl_width, impl_name = _impl_info(impl)
    if impl_class == "ptr":
        if letter in ("S", "H", "X"):
            # The 64-bit handle/value carries the address (legacy contract).
            return f"reinterpret_cast<{impl_name}>({value})"
        return value
    if letter_class == "float" and impl_class in ("int", "uword"):
        # Float values travel into integer-word slots as bit patterns.
        bits = (
            f"DbpFloatToBits32(args[{index}].as.f32)"
            if letter == "F"
            else f"DbpDoubleToBits64(args[{index}].as.f64)"
        )
        need = 32 if letter == "F" else 64
        if impl_width < need:
            return f"static_cast<{impl_name}>({bits})"
        return bits
    if letter_class == "int" and impl_class == "float":
        return f"static_cast<{impl_name}>({value})"
    if letter_class in ("int", "str", "arr", "any") and impl_class in ("int", "uword"):
        if impl_width < letter_width:
            return f"static_cast<{impl_name}>({value})"
    return value


def demangle_base(mangled: str) -> str:
    """Extract the plain C++ function name from a decorated export."""
    name = mangled.split("@@")[0]
    return name[1:] if name.startswith("?") else name


def _split_msvc_tokens(sig: str) -> list[str]:
    """Split an MSVC return+params signature into type tokens.

    Ported from tools/rc-audit/rc_audit.py (same verified rules): handles
    two-character wide tokens (``_K``), pointer tokens (``P`` + optional
    ``E`` + two-char pointee, e.g. ``PEAD`` = char*), and the ``0``-``9``
    abbreviations meaning "repeat an earlier type".
    """
    toks: list[str] = []
    i = 0
    n = len(sig)
    while i < n:
        c = sig[i]
        if c == "_" and i + 1 < n:
            toks.append(sig[i:i + 2])
            i += 2
        elif c == "P" and i + 1 < n:
            j = i + 1
            if sig[j] == "E":
                j += 1
            toks.append(sig[i:min(j + 2, n)])
            i = min(j + 2, n)
        else:
            toks.append(c)
            i += 1
    return toks


def true_arity(mangled: str) -> int:
    """Decode the TRUE binary parameter count from a decorated export name.

    ``?SMEMAvailable@@YAHH@Z`` -> 1 (YA prefix, H return, one H param);
    ``?Dir@@YAXXZ`` -> 0 (lone X is the void terminator). Used as an
    independent cross-check against header-driven call shaping: any
    disagreement fails generation loudly instead of mis-shaping a call.
    """
    body = mangled.split("@@")[-1] if "@@" in mangled else mangled
    if body.startswith("Y"):
        body = body[2:] if len(body) > 2 else ""
    # Terminator is "@Z", collapsing to a bare "Z" in void-param forms.
    if body.endswith("Z"):
        body = body[:-1]
    if body.endswith("@"):
        body = body[:-1]
    toks = _split_msvc_tokens(body)
    if not toks:
        return 0
    params = toks[1:]  # first token is the return type
    if params == ["X"]:
        return 0
    return len(params)


def parse_rc_line(raw: str) -> Command | None:
    """Parse one `.rc` command string. Returns None for blank lines."""
    line = raw.strip().strip('"')
    if not line:
        return None
    match = LINE_RE.match(line)
    if match is None:
        # Repair malformed lines missing the `?` separator before the
        # decorated name (Bullet's Script1.RC has two; the prebuilt DLL
        # proves the leading-? export exists, legacy registers them broken).
        repaired = re.sub(
            r"%([A-Za-z_][A-Za-z0-9_]*@@)",
            r"%?\1",
            line,
            count=1,
        )
        if repaired != line:
            print(f"  REPAIRED missing sep: {line}", file=sys.stderr)
            return parse_rc_line(repaired)
        raise ValueError(f"unrecognised command-table line: {raw!r}")

    keyword = match.group("keyword")
    sig = match.group("sig")
    mangled = match.group("mangled")
    help_text = (match.group("help") or "").strip()

    is_expression = keyword.endswith("[")
    if is_expression:
        keyword = keyword[:-1]

    return_letter = ""
    by_ref_out = False
    star_index = -1
    params = sig
    if params == "0":
        params = ""
    star = params.find("*")
    if star != -1:
        # '<letter>*' — the starred param is a by-ref out variable.
        by_ref_out = True
        return_letter = params[star - 1] if star > 0 else ""
        star_index = star - 1 if star > 0 else -1
        params = params[:star] + params[star + 1:]
    elif is_expression and params:
        return_letter = params[0]
        params = params[1:]

    if return_letter and return_letter not in TYPE_MAP:
        raise ValueError(f"unknown type letter {return_letter!r} in: {raw!r}")
    for letter in params:
        if letter not in TYPE_MAP:
            raise ValueError(f"unknown param letter {letter!r} in: {raw!r}")

    return_type = TYPE_MAP[return_letter][0] if return_letter else "kDbpVoid"
    base = demangle_base(mangled)
    return Command(
        keyword=keyword.strip(),
        param_sig=params,
        return_type=return_type,
        return_letter=return_letter,
        by_ref_out=by_ref_out,
        star_index=star_index,
        mangled=mangled,
        base_name=base,
        call_name=base,  # refined by convert_rc_file against the impl header
        ident=_c_identifier(keyword.strip()),
        flags=1 if by_ref_out else 0,
        help_text=help_text,
        is_expression=is_expression,
    )


def _c_identifier(keyword: str) -> str:
    cleaned = re.sub(r"[^0-9A-Za-z]+", "_", keyword).strip("_")
    return cleaned or "Command"


def finalize_commands(
    commands: list[Command], declared: set[str]
) -> list[Command]:
    """Resolve call names and assign unique wrapper identifiers.

    Distinct keywords can sanitize to the same C identifier ("EXECUTE FILE"
    appears twice, "READ FILEMAP STRING" vs "READ FILEMAP STRING$"): later
    collisions get a _2/_3 suffix so both the descriptor rows and the
    wrapper definitions agree.
    """
    used: dict[str, int] = {}
    for cmd in commands:
        cmd.call_name = resolve_call_name(cmd.base_name, declared)
        base = _c_identifier(cmd.keyword)
        used[base] = used.get(base, 0) + 1
        cmd.ident = base if used[base] == 1 else f"{base}_{used[base]}"
    return commands


def convert_rc_text_for_test(text: str, plugin: str) -> tuple[str, str]:
    """Self-test helper: convert bare command lines (no .rc quoting)."""
    parsed = [
        parse_rc_line(line) for line in text.splitlines() if line.strip()
    ]
    commands = finalize_commands(
        [cmd for cmd in parsed if cmd is not None], set()
    )
    return emit_descriptor(plugin, commands), emit_wrappers(plugin, commands)


def emit_descriptor(plugin: str, commands: list[Command]) -> str:
    rows = []
    for cmd in commands:
        help_c = cmd.help_text.replace("\\", "\\\\").replace('"', '\\"')
        star_idx = (
            cmd.star_index + 1 if cmd.by_ref_out and cmd.star_index >= 0 else 0
        )
        rows.append(
            f'    {{"{cmd.keyword}", "{cmd.param_sig}", {cmd.return_type}, '
            f'"{help_c}", &{cmd.ident}_Invoke, {cmd.flags}, {star_idx}}}, '
            f"// legacy: ?{cmd.mangled}"
        )
    body = "\n".join(rows)
    forwards = "\n".join(
        f"static DbpStatus {cmd.ident}_Invoke("
        "const DbpCallContext*, const DbpValue*, DbpValue*);"
        for cmd in commands
    )
    return (
        f"// GENERATED by migrate_rc_to_descriptor.py — do not hand-edit.\n"
        f"// Plugin: {plugin} ({len(commands)} commands)\n"
        f"{forwards}\n"
        f"static const DbpCommandDesc k{plugin}Commands[] = {{\n{body}\n}};\n"
    )


def emit_wrappers(
    plugin: str,
    commands: list[Command],
    arities: dict[str, list[int]] | None = None,
    param_types: dict[str, list[str]] | None = None,
    return_kinds: dict[str, str] | None = None,
    macro_undefs: list[str] | None = None,
    forward_decls: dict[str, str] | None = None,
) -> str:
    parts: list[str] = [
        "// GENERATED by migrate_rc_to_descriptor.py — do not hand-edit.",
        "// Each wrapper forwards to the plugin's own C++ implementation,",
        "// called by its plain (undecorated) name inside this DLL.",
        "// Call shapes follow the impl-header arity and parameter types:",
        "// hidden string-dest slots come first, by-ref out slots never",
        "// reach the callee, char* takes the handle as its buffer, float",
        "// values into integer slots travel as bit patterns.",
        "// Requires DbpPluginAbi.h to be included BEFORE this file (the",
        "// owning .cpp includes it via its own relative path).",
        "",
    ]
    if macro_undefs:
        parts.append(
            "// Windows.h macro hygiene, mirrored from the plugin's own "
            "sources so wrappers bind the spelling the plugin defined."
        )
        parts.extend(f"#undef {name}" for name in macro_undefs)
        parts.append("")
    if forward_decls:
        parts.append(
            "// Forward declarations for overloads the wrapper TU cannot "
            "otherwise name (sibling headers, harvested definitions). Each "
            "selected overload gets its own declaration."
        )
        parts.extend(sorted(forward_decls))
        parts.append("")
    arities = arities or {}
    param_types = param_types or {}
    return_kinds = return_kinds or {}
    # DbpType slot -> C++ member. Every value return crosses the boundary
    # through an explicit static_cast (int->float loses precision at any
    # width, DWORD_PTR->int32_t narrows): the cast documents the legacy
    # conversion instead of hiding it behind a C4244 warning.
    slot_member = {
        "kDbpInt32": "i32",
        "kDbpUInt32": "u32",
        "kDbpFloat32": "f32",
        "kDbpBool32": "b32",
        "kDbpInt8": "i8",
        "kDbpInt16": "i16",
        "kDbpInt64": "i64",
        "kDbpString": "str",
        "kDbpFloat64": "f64",
        "kDbpArrayHandle": "arr",
        "kDbpAny": "any",
    }
    slot_ctype = {
        "i32": "int32_t", "u32": "uint32_t", "f32": "float",
        "b32": "int32_t", "i8": "int8_t", "i16": "int16_t",
        "i64": "int64_t", "str": "DbpStringHandle", "f64": "double",
        "arr": "DbpArrayHandle", "any": "DbpAnyValue",
    }
    for cmd in commands:
        ident = cmd.ident
        call_args = ", ".join(build_call_args(cmd, arities, param_types))
        lines = [
            f"static DbpStatus {ident}_Invoke(const DbpCallContext* ctx,",
            "                                    const DbpValue* args,",
            "                                    DbpValue* ret) {",
        ]
        if "ctx" not in call_args:
            lines.append("    (void)ctx;")
        if "args[" not in call_args:
            lines.append("    (void)args;")
        if cmd.by_ref_out or cmd.return_type == "kDbpVoid":
            lines.append(f"    {cmd.call_name}({call_args});")
            lines.append("    (void)ret;")
        else:
            accessor = slot_member[cmd.return_type]
            ctype = slot_ctype[accessor]
            if cmd.resolved_overload is not None:
                ret_kind = cmd.resolved_overload[1]
            else:
                ret_kind = return_kinds.get(cmd.call_name, "unknown")
            # Float slots fed by integer words carry float BITS (the
            # SDK_FLOAT pattern: impl returns DWORD bit patterns, legacy
            # stores them verbatim). Width-exact transport only.
            int_widths = {
                "i32": 32, "u32": 32, "i8": 8, "i16": 16,
                "i64": 64, "u64": 64, "uword": 64,
            }
            if accessor == "f32" and int_widths.get(ret_kind) == 32:
                call = (
                    f"DbpDwordToFloat({cmd.call_name}({call_args}))"
                )
            elif accessor == "f64" and int_widths.get(ret_kind) == 64:
                call = (
                    f"DbpQwordToDouble({cmd.call_name}({call_args}))"
                )
            elif ret_kind == "uword":
                # Integer word (DWORD_PTR/SIZE_T): integer conversion.
                call = f"static_cast<{ctype}>({cmd.call_name}({call_args}))"
            elif ret_kind in ("ptr64", "charptr"):
                slot_width = {
                    "i32": 32, "u32": 32, "f32": 32, "b32": 32,
                    "i8": 8, "i16": 16, "i64": 64, "str": 64, "f64": 64,
                    "arr": 64, "any": 64,
                }[accessor]
                if slot_width < 64:
                    raise ValueError(
                        f"pointer return of {cmd.call_name} would truncate "
                        f"into {cmd.return_type}"
                    )
                call = (
                    f"reinterpret_cast<{ctype}>({cmd.call_name}({call_args}))"
                )
            else:
                call = f"static_cast<{ctype}>({cmd.call_name}({call_args}))"
            lines.append(f"    ret->type = {cmd.return_type};")
            lines.append(f"    ret->as.{accessor} = {call};")
        lines.append("    return kDbpOk;")
        lines.append("}")
        parts.append("\n".join(lines))
    parts.append(
        "\n".join(
            [
                f"static const DbpPluginDescriptor k{plugin}Descriptor = {{",
                "    DBP_PLUGIN_ABI_MAGIC,",
                "    DBP_PLUGIN_ABI_VERSION,",
                f'    "{plugin}",',
                "    1,",
                f"    (uint32_t)(sizeof(k{plugin}Commands) / sizeof(k{plugin}Commands[0])),",
                f"    k{plugin}Commands,",
                "    nullptr, // onLoad: wire the legacy Constructor here",
                "    nullptr, // onUnload: wire the legacy Destructor here",
                "};",
                "",
                "extern \"C\" {",
                "__declspec(dllexport) const DbpPluginDescriptor* Dbp_GetPluginDescriptor(void) {",
                f"    return &k{plugin}Descriptor;",
                "}",
                "__declspec(dllexport) DbpStatus Dbp_InitializePlugin(const DbpHostServices* host) {",
                "    return Dbp_ValidateHostServices(host) == nullptr ? kDbpOk : kDbpErrHostRejected;",
                "}",
                "__declspec(dllexport) void Dbp_ShutdownPlugin(void) {}",
                '} // extern "C"',
            ]
        )
    )
    text = "\n".join(parts) + "\n"
    bit_helpers = {
        "DbpFloatToBits32(": (
            "static inline uint32_t DbpFloatToBits32(float value) {\n"
            "    uint32_t bits = 0;\n"
            "    memcpy(&bits, &value, sizeof(bits));\n"
            "    return bits;\n"
            "}"
        ),
        "DbpDoubleToBits64(": (
            "static inline uint64_t DbpDoubleToBits64(double value) {\n"
            "    uint64_t bits = 0;\n"
            "    memcpy(&bits, &value, sizeof(bits));\n"
            "    return bits;\n"
            "}"
        ),
        "DbpDwordToFloat(": (
            "static inline float DbpDwordToFloat(uint32_t bits) {\n"
            "    float value = 0.0f;\n"
            "    memcpy(&value, &bits, sizeof(value));\n"
            "    return value;\n"
            "}"
        ),
        "DbpQwordToDouble(": (
            "static inline double DbpQwordToDouble(uint64_t bits) {\n"
            "    double value = 0.0;\n"
            "    memcpy(&value, &bits, sizeof(value));\n"
            "    return value;\n"
            "}"
        ),
    }
    used = [name for name in bit_helpers if name in text]
    if used:
        helpers = ["#include <cstdint>", "#include <cstring>", ""]
        helpers.extend(bit_helpers[name] for name in used)
        marker = (
            "// owning .cpp includes it via its own relative path).\n"
        )
        assert marker in text, "wrapper header comment moved; fix helper splice"
        text = text.replace(marker, marker + "\n".join(helpers) + "\n", 1)
    return text


def read_rc_text(rc_path: Path) -> str:
    """Read a legacy .rc file: UTF-8 (with BOM) first, cp1252 fallback.

    The SDK string tables carry cp1252 © bytes (see tools/rc-audit, which
    reads latin-1 for the same reason); strict UTF-8 would abort migration.
    """
    try:
        return rc_path.read_text(encoding="utf-8-sig")
    except UnicodeDecodeError:
        return rc_path.read_text(encoding="cp1252")


# SDK convenience macros (CommonC.h #else branch = the DBPro-DLL build we
# migrate) expanded before any declaration parsing. SDK_RETSTR is special:
# it declares the hidden destination slot, so it expands to a full
# parameter including its trailing comma.
SDK_MACRO_EXPANSIONS: list[tuple[str, str]] = [
    ("SDK_RETSTR", "DWORD_PTR lpStr,"),
    ("SDK_LPSTR", "DWORD_PTR"),
    ("SDK_FLOAT", "DWORD"),
    ("SDK_BOOL", "int"),
]


def strip_cpp_comments(text: str) -> str:
    """Strip // and /* ... */ comments while preserving newline count."""
    return re.sub(
        r"//[^\n]*|/\*[\s\S]*?\*/",
        lambda m: "\n" * m.group(0).count("\n"),
        text,
    )


def expand_sdk_macros(header_text: str) -> str:
    """Expand object-like SDK_* convenience macros to their DBPro meanings."""
    expanded = header_text
    for macro, replacement in SDK_MACRO_EXPANSIONS:
        expanded = re.sub(r"\b" + macro + r"\b", replacement, expanded)
    return expanded


def preprocess_cpp_text(text: str) -> str:
    """Strip comments (ignoring disabled blocks like Bullet's OLD CODE) and expand SDK macros."""
    return expand_sdk_macros(strip_cpp_comments(text))


def convert_rc_file(
    rc_path: Path,
    plugin: str,
    impl_header: Path | None = None,
    exclude: set[str] | None = None,
) -> tuple[str, str]:
    commands: list[Command] = []
    for raw in read_rc_text(rc_path).splitlines():
        text = raw.strip()
        if not text or text.startswith("//") or text.startswith("#") or '"' not in raw:
            continue
        # String-table entries carry the payload inside double quotes.
        for payload in re.findall(r'"([^"\n]*%[^"\n]*)"', raw):
            try:
                cmd = parse_rc_line(payload)
            except ValueError as exc:
                print(f"  SKIP: {exc}", file=sys.stderr)
                continue
            if cmd is not None:
                commands.append(cmd)
    if not commands:
        raise ValueError(f"no command-table lines found in {rc_path}")
    # Resolve wrapper call names against the plugin's own impl header so
    # Win32-colliding spellings (CopyFileA) map to the declared name
    # (CopyFile, _MBCS-mapped at compile time).
    declared: set[str] = set()
    header_candidates: list[Path] = []
    if impl_header is not None:
        header_candidates.append(impl_header)
    header_candidates += [
        rc_path.parent / f"c{plugin.lower()}c.h",
        rc_path.parent / f"{plugin}.h",
    ]
    for candidate in header_candidates:
        if candidate.is_file():
            declared |= collect_declared_names(
                preprocess_cpp_text(read_rc_text(candidate))
            )
    arities: dict[str, list[int]] = {}
    param_types: dict[str, list[str]] = {}
    return_kinds: dict[str, str] = {}
    macro_undefs: list[str] = []
    overloads: dict[str, list[tuple[list[str], str, str]]] = {}
    # Declaration sources: the impl header plus every sibling header —
    # plugins spread declarations across several headers (Enhancements:
    # Core.h + FileBlocks*.h + IPC.h + OSMemory.h).
    decl_headers: list[Path] = []
    if impl_header is not None and impl_header.is_file():
        decl_headers.append(impl_header)
        decl_headers.extend(
            sibling
            for sibling in sorted(impl_header.parent.glob("*.h"))
            if sibling != impl_header
        )
    for header_path in decl_headers:
        header_text = preprocess_cpp_text(read_rc_text(header_path))
        declared |= collect_declared_names(header_text)
        for name, counts in collect_arities(header_text).items():
            slot = arities.setdefault(name, [])
            for count in counts:
                if count not in slot:
                    slot.append(count)
        for name, params in collect_param_types(header_text).items():
            param_types.setdefault(name, params)
        for name, kind in (
            (name, kind)
            for name, (_, kind) in collect_signatures(header_text).items()
        ):
            return_kinds.setdefault(name, kind)
        for name, variants in collect_overloads(header_text).items():
            overloads.setdefault(name, []).extend(variants)
    # Shapes declared in the IMPL HEADER file itself: the wrapper TU
    # includes exactly this header, so only these need no forward decl.
    # (Sibling-header and harvested shapes get declarations emitted below.)
    impl_shapes: dict[str, list[list[str]]] = {}
    if impl_header is not None and impl_header.is_file():
        for name, variants in collect_overloads(
            preprocess_cpp_text(read_rc_text(impl_header))
        ).items():
            impl_shapes.setdefault(name, []).extend(
                params for params, _, _ in variants
            )
    if impl_header is not None and impl_header.is_file():
        for sibling in sorted(impl_header.parent.glob("*.cpp")):
            try:
                sibling_text = strip_cpp_comments(read_rc_text(sibling))
            except OSError:
                continue
            macro_undefs.extend(
                name
                for name in collect_undefs(sibling_text)
                if name not in macro_undefs
            )
            # Harvest definitions as fallback declaration sources (headers
            # first: setdefault keeps every header-derived entry).
            for name, variants in collect_definitions(
                expand_sdk_macros(sibling_text)
            ).items():
                declared.add(name)
                slot = arities.setdefault(name, [])
                into = overloads.setdefault(name, [])
                for params, kind, rettext in variants:
                    if len(params) not in slot:
                        slot.append(len(params))
                    param_types.setdefault(name, params)
                    return_kinds.setdefault(name, kind)
                    entry = (params, kind, rettext)
                    if entry not in into:
                        into.append(entry)
    for name in sorted(arities):
        arities[name] = sorted(arities[name])
    commands = finalize_commands(commands, declared)
    for cmd in commands:
        # Prefer pointer-safe *64 entry points (e.g. CallDLL64/_CallDLL64/CallDLLX64)
        # when declared alongside legacy DWORD variants and the command carries 'X'.
        if (
            ("X" in cmd.param_sig or cmd.return_letter == "X")
            and f"{cmd.call_name}64" in overloads
        ):
            cmd.call_name = f"{cmd.call_name}64"
            declared.add(cmd.call_name)
        cmd.resolved_overload = select_overload(cmd, overloads)
    # Explicit exclusions: current-object property forms (BITMAP EXIST and
    # kin) whose user slot never reaches the callee stay legacy-only. They
    # need statement-level preamble semantics that v1 does not define yet;
    # bridging them would silently change what object they query.
    # An entry may also carry its normalized signature ("KEYWORD%SIG%") to
    # drop a single dangling overload while keeping live siblings (e.g. a
    # .rc line whose callee exists in no header, no definition, and no
    # shipped binary, next to working overloads of the same keyword).
    excluded = {name.strip().upper() for name in (exclude or set())}
    if excluded:
        kept: list[Command] = []
        for cmd in commands:
            key = cmd.keyword.strip().upper()
            qualified = f"{key}%{cmd.param_sig.strip().upper()}%"
            if key in excluded or qualified in excluded:
                print(f"  EXCLUDED (legacy-only): {cmd.keyword}", file=sys.stderr)
            else:
                kept.append(cmd)
        commands = kept
    # Undeclared callees fail loudly: a wrapper calling a function the
    # plugin never declares can only end in LNK2019 (this caught the
    # dangling MULTIPLAYER START, whose export exists nowhere).
    undeclared = sorted(
        {cmd.call_name for cmd in commands if cmd.call_name not in declared}
    )
    if undeclared:
        raise ValueError(
            "wrappers would call undeclared functions "
            "(declare them or --exclude the commands):\n"
            + "\n".join(f"  {name}" for name in undeclared)
        )
    # Forward declarations for callees the wrapper TU cannot otherwise
    # name: anything not declared in the impl header it includes (sibling
    # headers, harvested definitions). The text comes from the SELECTED
    # overload, so declaration and call always agree. Keyed by full text:
    # overloads of one name each need their own declaration.
    forward_decls: dict[str, str] = {}
    for cmd in commands:
        if cmd.resolved_overload is None:
            continue
        name = cmd.call_name
        params, _, rettext = cmd.resolved_overload
        if params in impl_shapes.get(name, []):
            continue
        decl = f"{rettext} {name}({', '.join(params)});"
        forward_decls.setdefault(decl, decl)
    # Independent cross-check: the TRUE binary arity decoded from each
    # decorated export must equal the shaped call arity. Any disagreement
    # (e.g. an overload hiding from its header) fails generation loudly
    # instead of emitting a mis-shaped call.
    mismatches: list[str] = []
    for cmd in commands:
        try:
            expected = true_arity(cmd.mangled)
        except Exception:
            print(f"  NOTE: cannot decode arity of {cmd.mangled}", file=sys.stderr)
            continue
        try:
            shaped = build_call_args(cmd, arities, param_types)
        except ValueError as exc:
            mismatches.append(f"{cmd.keyword}: {exc}")
            continue
        if len(shaped) != expected:
            mismatches.append(
                f"{cmd.keyword}: shaped {len(shaped)} args "
                f"but {cmd.mangled} takes {expected}"
            )
    if mismatches:
        raise ValueError(
            "call-shape mismatches (fix the impl header or the .rc):\n"
            + "\n".join(mismatches)
        )
    return (
        emit_descriptor(plugin, commands),
        emit_wrappers(
            plugin,
            commands,
            arities,
            param_types,
            return_kinds,
            macro_undefs,
            forward_decls,
        ),
    )


def self_test() -> int:
    import tempfile

    fixtures = [
        "CLOSE FILE%L%?CloseFile@@YAXH@Z%File Number",
        "COPY FILE%SS%?CopyFileA@@YAX_K0@Z%Source Filename, Destination Filename",
        "FILE EXIST[%LS%?FileExist@@YAH_K@Z%Filename",
    ]
    commands = [parse_rc_line(f) for f in fixtures]
    assert commands[0] is not None and commands[0].keyword == "CLOSE FILE"
    assert commands[0].param_sig == "L" and commands[0].return_type == "kDbpVoid"
    assert commands[0].flags == 0
    assert commands[1] is not None and commands[1].param_sig == "SS"
    assert commands[1].return_type == "kDbpVoid"
    assert commands[1].base_name == "CopyFileA"
    assert commands[2] is not None and commands[2].is_expression
    assert commands[2].return_type == "kDbpInt32"
    assert commands[2].param_sig == "S"

    by_ref = parse_rc_line("READ BYTE%LL*%?ReadByte@@YAHH@Z%File Number, Variable")
    assert by_ref is not None
    assert by_ref.return_type == "kDbpInt32"
    assert by_ref.flags == 1, by_ref
    assert by_ref.param_sig == "LL", by_ref

    # Win32-colliding names resolve against the actually-declared impl names:
    # the .rc spells CopyFileA, the header declares CopyFile.
    assert resolve_call_name("CopyFileA", {"CopyFile"}) == "CopyFile"
    assert resolve_call_name("CloseFile", {"CloseFile"}) == "CloseFile"
    assert resolve_call_name("MysteryCmd", {"OtherCmd"}) == "MysteryCmd"

    # Wrapper call shaping follows the TRUE header arity, not the legacy
    # user-syntax letters (hidden string-dest slots and by-ref out slots
    # never reach the callee).
    fake_header = (
        "DARKSDK void CloseFile( int f );\n"
        "DARKSDK DWORD_PTR GetDir( DWORD_PTR pDestStr );\n"
        "DARKSDK int ReadFloat( int f );\n"
        "DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction );\n"
        "DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1 );\n"
        "DARKSDK void _CallDLL( int dllid, DWORD_PTR pDLLFunction, DWORD P1, DWORD P2 );\n"
    )
    arities = collect_arities(fake_header)
    assert arities == {"CloseFile": [1], "GetDir": [1], "ReadFloat": [1],
                       "_CallDLL": [2, 3, 4]}, arities
    # Overload selection follows the true slot count, not the first match.
    ov_cmd = parse_rc_line(
        "CALL DLL%LSXX%?_CallDLL@@YAXH_KKK@Z%DLL Number, Function Name"
    )
    assert ov_cmd is not None
    assert build_call_args(ov_cmd, arities, {}) == [
        "args[0].as.i32",
        "args[1].as.str",
        "args[2].as.any",
        "args[3].as.any",
    ]
    close_cmd = parse_rc_line("CLOSE FILE%L%?CloseFile@@YAXH@Z%File Number")
    getdir_cmd = parse_rc_line("GET DIR$[%S%?GetDir@@YA_K_K@Z")
    readfloat_cmd = parse_rc_line("READ FLOAT%LF*%?ReadFloat@@YAKH@Z%File Number, Variable")
    assert close_cmd is not None and getdir_cmd is not None and readfloat_cmd is not None
    assert build_call_args(close_cmd, arities) == ["args[0].as.i32"]
    assert build_call_args(getdir_cmd, arities) == ["(ctx ? ctx->oldDestStr : 0)"]
    assert build_call_args(readfloat_cmd, arities) == ["args[0].as.i32"]

    # Wrappers that never index args[] must silence C4100 explicitly, while
    # wrappers that do must not carry a redundant suppression; similarly ctx.
    padded = emit_wrappers("T", [getdir_cmd], arities)
    assert "(void)args;" in padded
    assert "(void)ctx;" not in padded
    used = emit_wrappers("T", [close_cmd], arities)
    assert "(void)args;" not in used
    assert "(void)ctx;" in used

    # Narrowing callee results (DWORD_PTR impl, int language slot) get an
    # explicit legacy-preserving static_cast instead of a C4244 warning.
    sigs = collect_signatures(
        "DARKSDK DWORD_PTR CallDLL( int a, DWORD_PTR b );\n"
        "DARKSDK int Foo( int a );\n"
    )
    assert sigs["CallDLL"] == (2, "uword"), sigs
    assert sigs["Foo"] == (1, "i32"), sigs
    narrow_cmd = parse_rc_line(
        "CALL DLL[%LL%?CallDLL@@YAHH_K@Z%DLL Number, Function Name"
    )
    assert narrow_cmd is not None
    narrow_cmd.call_name = "CallDLL"
    narrow_wrap = emit_wrappers("T", [narrow_cmd], {"CallDLL": [1]})
    assert "static_cast<int32_t>(CallDLL(" in narrow_wrap, narrow_wrap
    wide_wrap = emit_wrappers("T", [close_cmd], arities)
    assert "static_cast" not in wide_wrap

    # Opaque words pass through, opaque pointers reinterpret, integers
    # keep their signedness/width contract — all explicit, none guessed.
    assert _impl_info("DWORD_PTR") == ("uword", 64, "DWORD_PTR")
    assert _impl_info("LPSTR") == ("ptr", 64, "LPSTR")
    assert _impl_info("HANDLE") == ("ptr", 64, "HANDLE")
    assert _impl_info("int") == ("int", 32, "int")
    assert _impl_info("char*") == ("ptr", 64, "char*")
    clip_cmd = parse_rc_line(
        "WRITE TO CLIPBOARD%S%?WriteToClipboard@@YAXPEAD@Z%String"
    )
    assert clip_cmd is not None
    assert build_call_args(
        clip_cmd, {"WriteToClipboard": 1}, {"WriteToClipboard": ["LPSTR"]}
    ) == ["reinterpret_cast<LPSTR>(args[0].as.str)"]

    # int->float is precision-losing at any width: always cast value returns.
    tf_cmd = parse_rc_line("TF[%F%?TBar@@YAKXZ")
    assert tf_cmd is not None
    tf_cmd.call_name = "TBar"
    tf_wrap = emit_wrappers("T", [tf_cmd], {"TBar": [0]})
    assert "static_cast<float>(TBar()" in tf_wrap, tf_wrap

    # Win32-macro hygiene mirrors the plugin's own sources: #undef lines
    # in sibling .cpps are replicated so wrappers bind the same spelling
    # the plugin defined (FTP undefines DeleteFile to keep it literal).
    assert collect_undefs("int x;\n#undef DeleteFile\n#  undef CopyFile\n") == [
        "DeleteFile",
        "CopyFile",
    ]
    undef_wrap = emit_wrappers(
        "T", [close_cmd], {"CloseFile": [1]}, {}, {}, ["DeleteFile"]
    )
    assert "\n#undef DeleteFile\n" in undef_wrap, undef_wrap
    plain_wrap = emit_wrappers("T", [close_cmd], {"CloseFile": [1]})
    assert "#undef" not in plain_wrap

    # Pointer-returning impls into 64-bit slots reinterpret bit-exact
    # (legacy DWORD_PTR slots carried raw addresses); into narrower slots
    # generation fails loudly instead of truncating silently. Integer-word
    # returns (DWORD_PTR/SIZE_T) stay static_cast: integer-to-integer.
    ptr_cmd = parse_rc_line(
        "GET MEMBLOCK PTR[%RL%?GetMemblockPtr@@YAPEADH@Z%Memblock Number"
    )
    assert ptr_cmd is not None
    ptr_cmd.call_name = "GetMemblockPtr"
    ptr_wrap = emit_wrappers(
        "T", [ptr_cmd], {"GetMemblockPtr": [1]},
        {"GetMemblockPtr": ["int"]}, {"GetMemblockPtr": "charptr"},
    )
    assert "reinterpret_cast<int64_t>(GetMemblockPtr(" in ptr_wrap, ptr_wrap
    # DWORD-carried floats (the SDK_FLOAT pattern: impl returns float BITS
    # in a DWORD) transport bits into float slots, never value-convert.
    fret_cmd = parse_rc_line("GET THING[%FL%?GetThing@@YAKH@Z%Thing")
    assert fret_cmd is not None
    fret_cmd.call_name = "GetThing"
    fret_wrap = emit_wrappers(
        "T", [fret_cmd], {"GetThing": [1]},
        {"GetThing": ["int"]}, {"GetThing": "u32"},
    )
    assert "DbpDwordToFloat(GetThing(" in fret_wrap, fret_wrap
    assert "static inline float DbpDwordToFloat(uint32_t bits)" in fret_wrap
    word_cmd = parse_rc_line(
        "GET CLIPBOARD$[%S%?GetClipboard@@YA_K_K@Z"
    )
    assert word_cmd is not None
    word_cmd.call_name = "GetClipboard"
    word_wrap = emit_wrappers(
        "T", [word_cmd], {"GetClipboard": [1]},
        {"GetClipboard": ["DWORD_PTR"]}, {"GetClipboard": "uword"},
    )
    assert "static_cast<DbpStringHandle>(GetClipboard(" in word_wrap, word_wrap
    # X return (e.g. CALL DLL) must keep 64-bit DbpAnyValue without int32 truncation.
    xret_cmd = parse_rc_line("CALL DLL[%XLS%?CallDLL@@YA_KH_K@Z%DLL, Fn")
    assert xret_cmd is not None
    xret_wrap = emit_wrappers(
        "T", [xret_cmd], {"CallDLL": [2]},
        {"CallDLL": ["int", "DWORD_PTR"]}, {"CallDLL": "uword"},
    )
    assert xret_cmd.return_type == "kDbpAny"
    assert "static_cast<DbpAnyValue>(CallDLL(" in xret_wrap, xret_wrap
    assert "static_cast<int32_t>" not in xret_wrap, xret_wrap
    # Auto-route to *64 pointer-safe overload when declared alongside legacy DWORD variant.
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "sys.rc").write_text(
            'IDS_STRING1 "CALL DLL[%XLSX%?CallDLL@@YA_KH_KK@Z%DLL, Fn, P1"\n',
            encoding="utf-8",
        )
        (tmpd / "sys.h").write_text(
            "DARKSDK DWORD_PTR CallDLL( int dllid, DWORD_PTR fn, DWORD p1 );\n"
            "DARKSDK DWORD_PTR CallDLL64( int dllid, DWORD_PTR fn, DWORD_PTR p1 );\n",
            encoding="utf-8",
        )
        _, sys_wrap = convert_rc_file(tmpd / "sys.rc", "Sys", tmpd / "sys.h")
        assert "CallDLL64(args[0].as.i32, args[1].as.str, args[2].as.any)" in sys_wrap, sys_wrap
        assert "static_cast<DWORD>" not in sys_wrap, sys_wrap
    # By-ref '*' emits 1-based starIndex matching GetReturnParamPlace().
    byref_desc = emit_descriptor("File", [readfloat_cmd])
    assert "&READ_FLOAT_Invoke, 1, 2}" in byref_desc, byref_desc

    # True binary shapes: hidden string-dest slots come FIRST, starred
    # by-ref slots never reach the callee (cf. Right(dest,src,val) and
    # ReadByte(int) in CTextC.h/CFileC.h).
    right_cmd = parse_rc_line("RIGHT$[%SSL%?Right@@YA_K_K0H@Z%String, Value")
    assert right_cmd is not None and right_cmd.is_expression
    assert right_cmd.return_letter == "S"
    assert build_call_args(
        right_cmd,
        {"Right": 3},
        {"Right": ["DWORD_PTR", "DWORD_PTR", "int"]},
    ) == ["(ctx ? ctx->oldDestStr : 0)", "args[0].as.str", "args[1].as.i32"]
    readbyte_cmd = parse_rc_line(
        "READ BYTE%LL*%?ReadByte@@YAHH@Z%File Number, Variable"
    )
    assert readbyte_cmd is not None
    assert build_call_args(
        readbyte_cmd, {"ReadByte": [1]}, {"ReadByte": ["int"]}
    ) == ["args[0].as.i32"]

    # Impl-driven argument shaping: char* takes the handle as a buffer
    # pointer, DWORD_PTR takes float/double bit patterns, narrow impl
    # integer types take an explicit narrowing cast.
    impl_header = (
        "DARKSDK void Text( int x, int y, char* text );\n"
        "DARKSDK DWORD_PTR Str( DWORD_PTR fbits, DWORD_PTR dest );\n"
        "DARKSDK void TakeByte( unsigned char b );\n"
    )
    ptypes = collect_param_types(impl_header)
    assert ptypes["Text"] == ["int", "int", "char*"], ptypes
    assert ptypes["Str"] == ["DWORD_PTR", "DWORD_PTR"], ptypes
    text_cmd = parse_rc_line("TEXT%LLS%?Text@@YAXHHPEAD@Z%X, Y, String")
    str_cmd = parse_rc_line("STR$[%FS%?Str@@YA_K_M0@Z%Float")
    byte_cmd = parse_rc_line("TAKE BYTE%Y%?TakeByte@@YAXE@Z%Value")
    assert text_cmd is not None and str_cmd is not None and byte_cmd is not None
    assert build_call_args(text_cmd, {"Text": [3]}, ptypes) == [
        "args[0].as.i32",
        "args[1].as.i32",
        "reinterpret_cast<char*>(args[2].as.str)",
    ]
    # Impl-type-driven shaping: char* reinterprets the handle buffer,
    # float-into-integer slots travel as bit patterns, narrowing integers
    # take explicit casts.
    impl_ptypes = {
        "Text": ["int", "int", "char*"],
        "Str": ["DWORD_PTR", "float"],
        "TakeByte": ["unsigned char"],
        "TakeBits": ["DWORD_PTR"],
    }
    text_cmd = parse_rc_line("TEXT%LLS%?Text@@YAXHHPEAD@Z%X, Y, String")
    str2_cmd = parse_rc_line("STR$[%SF%?Str@@YA_K_KM@Z%Value")
    byte_cmd = parse_rc_line("TAKE BYTE%Y%?TakeByte@@YAXE@Z%Value")
    bit_cmd = parse_rc_line("TAKE BITS%F%?TakeBits@@YAXM@Z%Value")
    assert (
        text_cmd is not None
        and str2_cmd is not None
        and byte_cmd is not None
        and bit_cmd is not None
    )
    assert build_call_args(
        text_cmd,
        {"Text": [3]},
        impl_ptypes,
    ) == [
        "args[0].as.i32",
        "args[1].as.i32",
        "reinterpret_cast<char*>(args[2].as.str)",
    ]
    assert build_call_args(
        str2_cmd,
        {"Str": [2]},
        impl_ptypes,
    ) == [
        "(ctx ? ctx->oldDestStr : 0)",
        "args[0].as.f32",
    ]
    assert build_call_args(byte_cmd, {"TakeByte": [1]}, impl_ptypes) == [
        "args[0].as.i8"
    ]
    assert build_call_args(bit_cmd, {"TakeBits": [1]}, impl_ptypes) == [
        "DbpFloatToBits32(args[0].as.f32)"
    ]
    # Overload selection scores user letters against impl parameter types:
    # S wants a 64-bit word, so (DWORD_PTR,int) beats (DWORD,int) even
    # though both have arity 2 (this is LOAD ANIMATION's real shape).
    overloads = collect_overloads(
        "DARKSDK void LoadAnimation( DWORD pFilename, int iIndex );\n"
        "DARKSDK void LoadAnimation( DWORD_PTR pFilename, int animindex );\n"
    )
    assert [len(p) for p, _, _ in overloads["LoadAnimation"]] == [2, 2]
    la_cmd = parse_rc_line(
        "LOAD ANIMATION%SL%?LoadAnimation@@YAXPEADH@Z%Filename,Animation Number"
    )
    assert la_cmd is not None
    picked = select_overload(la_cmd, overloads)
    assert picked == (["DWORD_PTR", "int"], "void", "void"), picked
    # Arity fit outranks type score: a zero-slot command picks the void
    # overload even though the int overload is declared first.
    be_cmd = parse_rc_line(
        "BITMAP EXIST[%L%?BitmapExist@@YAHXZ%Bitmap Number"
    )
    assert be_cmd is not None
    be_overloads = {
        "BitmapExist": [([], "i32", "int"), (["int"], "i32", "int")],
    }
    assert select_overload(be_cmd, be_overloads) == ([], "i32", "int")
    # A starred slot survives when the true arity keeps it (ReadString
    # really takes (file, dest); ReadByte really takes (file) only).
    rs_cmd = parse_rc_line(
        "READ STRING%LS*%?ReadString@@YA_KH_K@Z%File Number, Variable String"
    )
    assert rs_cmd is not None and rs_cmd.by_ref_out
    assert build_call_args(
        rs_cmd, {"ReadString": 2}, {"ReadString": ["int", "DWORD_PTR"]}
    ) == ["args[0].as.i32", "args[1].as.str"]
    # H: array-handle slots travel pointer-width as kDbpArrayHandle / DbpArrayHandle.
    assert TYPE_MAP["H"] == ("kDbpArrayHandle", "arr")
    assert LETTER_INFO["H"] == ("arr", 64, "arr")
    assert TYPE_MAP["X"] == ("kDbpAny", "any")
    assert LETTER_INFO["X"] == ("any", 64, "any")
    h_cmd = parse_rc_line(
        "MAKE MEMBLOCK FROM ARRAY%LH%?CreateMemblockFromArray@@YAXH_K@Z"
        "%Memblock Number, Array Name(0)"
    )
    assert h_cmd is not None
    assert build_call_args(
        h_cmd,
        {"CreateMemblockFromArray": 2},
        {"CreateMemblockFromArray": ["int", "DWORD_PTR"]},
    ) == ["args[0].as.i32", "args[1].as.arr"]
    # Unknown letters fail with a clean error naming the command.
    q_cmd = parse_rc_line("BAD%L%?Bad@@YAXH@Z%X")
    assert q_cmd is not None
    q_cmd.param_sig = "LQ"  # bypass ingestion validation to test shaping
    try:
        build_call_args(q_cmd, {"Bad": 2}, {})
    except ValueError as exc:
        assert "'Q'" in str(exc) and "BAD" in str(exc), exc
    else:
        raise AssertionError("unknown letter did not fail")

    # Legacy .rc files are cp1252-encoded (© bytes); reading must survive them.

    with tempfile.NamedTemporaryFile(
        suffix=".rc", delete=False
    ) as tmp:
        tmp.write(
            'IDS_STRING1 "DIR$[%S%?Dir@@YA_K_K@Z\xa9"\n'.encode("cp1252")
        )
        tmp_path = Path(tmp.name)
    try:
        text = read_rc_text(tmp_path)
        assert "DIR$" in text, text
    finally:
        tmp_path.unlink()

    # End-to-end plumbing: comment stripping + SDK macro expansion +
    # impl-header types must all reach emitted wrappers.
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "mini.rc").write_text(
            'IDS_STRING1 "TEXT%LLS%?Text@@YAXHHPEAD@Z%X, Y, String"\n'
            'IDS_STRING2 "GET X[%FL%?GetX@@YAKH@Z%ID"\n'
            'IDS_STRING3 "GET NAME$[%SL%?GetName@@YA_K_KH@Z%ID"\n',
            encoding="utf-8",
        )
        (tmpd / "mini.h").write_text(
            "DARKSDK void Text( int x, int y, char* text );\n"
            "DARKSDK SDK_FLOAT GetX( int id );\n"
            "DARKSDK SDK_LPSTR GetName( SDK_RETSTR int id );\n",
            encoding="utf-8",
        )
        _, mini_wrap = convert_rc_file(tmpd / "mini.rc", "Mini", tmpd / "mini.h")
        assert "reinterpret_cast<char*>(args[2].as.str)" in mini_wrap, mini_wrap
        assert "DbpDwordToFloat(GetX(" in mini_wrap, mini_wrap
        assert "GetName((ctx ? ctx->oldDestStr : 0), args[0].as.i32)" in mini_wrap, mini_wrap
    # Commented-out definitions (like Bullet's /* ODE OLD CODE ... */) must not be harvested.
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "cmt.rc").write_text(
            'IDS_STRING1 "GHOST%L%?Ghost@@YAXH@Z%X"\n',
            encoding="utf-8",
        )
        (tmpd / "cmt.h").write_text("DARKSDK void Real( void );\n", encoding="utf-8")
        (tmpd / "cmt.cpp").write_text(
            "/* OLD CODE\nvoid Ghost( int x )\n{\n}\n*/\n", encoding="utf-8"
        )
        try:
            convert_rc_file(tmpd / "cmt.rc", "Cmt", tmpd / "cmt.h")
        except ValueError as exc:
            assert "Ghost" in str(exc), exc
        else:
            raise AssertionError("commented-out definition was harvested")

    # Declaration sources are every header beside the impl header: a
    # command declared in a sibling header (Enhancements spreads decls
    # across Core.h/FileBlocks*.h/IPC.h/OSMemory.h) must resolve.
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "multi.rc").write_text(
            'IDS_STRING1 "DO OTHER%L%?OtherCmd@@YAXH@Z%X"\n',
            encoding="utf-8",
        )
        (tmpd / "main.h").write_text(
            "DARKSDK void MainCmd( int x );\n",
            encoding="utf-8",
        )
        (tmpd / "other.h").write_text(
            "DARKSDK void OtherCmd( int x );\n",
            encoding="utf-8",
        )
        _, multi_wrap = convert_rc_file(tmpd / "multi.rc", "Multi", tmpd / "main.h")
        assert "OtherCmd(args[0].as.i32)" in multi_wrap, multi_wrap

    # Harvested-only callees (defined with no header declaration) get an
    # emitted forward declaration so the wrapper TU links.
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "harv.rc").write_text(
            'IDS_STRING1 "DO SOLO%L%?SoloCmd@@YAXH@Z%X"\n',
            encoding="utf-8",
        )
        (tmpd / "solo.h").write_text(
            "DARKSDK void Unrelated( void );\n",
            encoding="utf-8",
        )
        (tmpd / "solo.cpp").write_text(
            "void SoloCmd( int x )\n{\n}\n",
            encoding="utf-8",
        )
        _, harv_wrap = convert_rc_file(tmpd / "harv.rc", "Harv", tmpd / "solo.h")
        assert "void SoloCmd(int);" in harv_wrap, harv_wrap
        assert "SoloCmd(args[0].as.i32)" in harv_wrap, harv_wrap

    # Undeclared callees fail generation loudly (caught a dangling
    # MULTIPLAYER START whose export exists nowhere).
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "dang.rc").write_text(
            'IDS_STRING1 "DO GHOST%L%?GhostCmd@@YAXH@Z%X"\n',
            encoding="utf-8",
        )
        (tmpd / "dang.h").write_text(
            "DARKSDK void RealCmd( int x );\n",
            encoding="utf-8",
        )
        try:
            convert_rc_file(tmpd / "dang.rc", "Dang", tmpd / "dang.h")
        except ValueError as exc:
            assert "GhostCmd" in str(exc), exc
        else:
            raise AssertionError("undeclared callee did not fail generation")

    # Definition harvesting: functions defined (but never declared) in
    # sibling .cpps still resolve — Enhancements defines 40 command bodies
    # with no header declaration at all.
    harvested = collect_definitions(
        "void AddFileToBlock ( int iID, char* szFile )\n"
        "{\n"
        "}\n"
        "DARKSDK int GetInstalledMemory ( int iReturn )\n"
        "{\n"
        "}\n"
        "int helper( int x ) { return x; }\n"
        "void caller( void )\n"
        "{\n"
        "    if ( x ) { y(); }\n"
        "    for ( int i = 0; i < 3; ++i ) { z(); }\n"
        "}\n"
    )
    assert harvested["AddFileToBlock"] == [
        (["int", "char*"], "void", "void")], harvested
    assert harvested["GetInstalledMemory"] == [
        (["int"], "i32", "int")], harvested
    assert harvested["helper"] == [(["int"], "i32", "int")], harvested
    assert "if" not in harvested and "for" not in harvested
    # Block comments annotating unnamed params must not poison types.
    assert _param_texts("int iID, char* /*dwKey*/") == ["int", "char*"]
    # Static definitions stay invisible (internal linkage): harvesting
    # them would emit declarations that can never link.
    static_probe = collect_definitions(
        "static void hidden( int x )\n{\n}\n"
    )
    assert "hidden" not in static_probe, static_probe
    # DLLEXPORT-prefixed definitions (DarkLIGHTS style) harvest with the
    # storage macro stripped from the return text: forward declarations
    # must compile in a TU that never defines DLLEXPORT.
    dll_probe = collect_definitions(
        "DLLEXPORT void LMStart ( )\n{\n}\n"
        "DLLEXPORT LPSTR LMGetStatus( void )\n{\n}\n"
    )
    assert dll_probe["LMStart"] == [([], "void", "void")], dll_probe
    assert dll_probe["LMGetStatus"] == [([], "ptr64", "LPSTR")], dll_probe

    # Explicit exclusions: current-object property forms whose user slot
    # never reaches the callee stay legacy-only, loudly listed.
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "exc.rc").write_text(
            'IDS_STRING1 "BITMAP EXIST[%LL%?BitmapExist@@YAHXZ%Bitmap Number"\n'
            'IDS_STRING2 "CLOSE FILE%L%?CloseFile@@YAXH@Z%File Number"\n',
            encoding="utf-8",
        )
        (tmpd / "exc.h").write_text(
            "DARKSDK int BitmapExist( void );\n"
            "DARKSDK void CloseFile( int f );\n",
            encoding="utf-8",
        )
        desc_text, _ = convert_rc_file(
            tmpd / "exc.rc", "Exc", tmpd / "exc.h", {"BITMAP EXIST"}
        )
        assert "CLOSE FILE" in desc_text
        assert "BITMAP EXIST" not in desc_text

    # Mangled-name cross-check: the TRUE binary arity decoded from the
    # decorated export must equal the shaped call arity, or generation
    # fails loudly (this caught SMEMAvailable(int) hiding from its header).
    assert true_arity("?SMEMAvailable@@YAHH@Z") == 1
    assert true_arity("?SMEMAvailable@@YAHXZ") == 0
    assert true_arity("?CopyFileA@@YAX_K0@Z") == 2
    assert true_arity("?Text@@YAXHHPEAD@Z") == 3
    assert true_arity("?Dir@@YAXXZ") == 0
    # Malformed .rc lines missing the `?` separator before the decorated
    # name (Bullet's Script1.RC has two) are repaired — the prebuilt DLL
    # proves the leading-? export exists; legacy registers them broken.
    repaired = parse_rc_line(
        "ODE CREATE STATIC SPHERE%L%ODE_CreateStaticSphere@@YAXH@Z%"
    )
    assert repaired is not None
    assert repaired.keyword == "ODE CREATE STATIC SPHERE", repaired
    assert repaired.base_name == "ODE_CreateStaticSphere", repaired
    assert repaired.param_sig == "L", repaired
    # SDK convenience macros expand to their DBPro-DLL meanings before any
    # declaration parsing (CommonC.h #else branch — the plugin build):
    # SDK_RETSTR declares the hidden destination slot.
    expanded = expand_sdk_macros(
        "DARKSDK SDK_LPSTR GetLimbName( SDK_RETSTR int iID, int iLimbID );\n"
        "DARKSDK SDK_FLOAT GetX( void );\n"
        "DARKSDK void SetIt( SDK_BOOL bFlag );\n"
    )
    assert "GetLimbName( DWORD_PTR lpStr, int iID, int iLimbID )" in expanded, expanded
    assert "DWORD GetX( void )" in expanded, expanded
    assert "SetIt( int bFlag )" in expanded, expanded
    for macro in ("SDK_RETSTR", "SDK_LPSTR", "SDK_FLOAT", "SDK_BOOL"):
        assert macro not in expanded, (macro, expanded)
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "bad.rc").write_text(
            'IDS_STRING1 "MODE THING[%LL%?SMEMAvailable@@YAHH@Z%Mode"\n',
            encoding="utf-8",
        )
        (tmpd / "bad.h").write_text(
            "DARKSDK int SMEMAvailable( void );\n",
            encoding="utf-8",
        )
        try:
            convert_rc_file(tmpd / "bad.rc", "Bad", tmpd / "bad.h")
        except ValueError as exc:
            assert "SMEMAvailable" in str(exc), exc
        else:
            raise AssertionError("arity mismatch did not fail generation")

    # Qualified exclusion "KEYWORD%SIG%" drops only that signature entry
    # (for .rc lines whose callee exists nowhere, like a dangling 4-arg
    # overload next to live 1/3/6-arg siblings); the bare keyword still
    # drops every overload. Without any exclusion the dangling callee
    # must fail loudly.
    with tempfile.TemporaryDirectory() as tmpdir:
        tmpd = Path(tmpdir)
        (tmpd / "qual.rc").write_text(
            'IDS_STRING1 "THING ONE%L%?ThingOne@@YAXH@Z%One"\n'
            'IDS_STRING2 "THING ONE%LFFF%?ThingTwo@@YAXHMMM@Z%One, X, Y, Z"\n',
            encoding="utf-8",
        )
        (tmpd / "qual.h").write_text(
            "DARKSDK void ThingOne( int a );\n",
            encoding="utf-8",
        )
        try:
            convert_rc_file(tmpd / "qual.rc", "Qual", tmpd / "qual.h")
        except ValueError as exc:
            assert "ThingTwo" in str(exc), exc
        else:
            raise AssertionError("dangling callee did not fail generation")
        qdesc, qwrap = convert_rc_file(
            tmpd / "qual.rc", "Qual", tmpd / "qual.h", {"THING ONE%LFFF%"}
        )
        assert '"THING ONE"' in qdesc, qdesc
        assert "ThingOne" in qwrap, qwrap
        assert "ThingTwo" not in qwrap, qwrap
        bdesc, _ = convert_rc_file(
            tmpd / "qual.rc", "Qual", tmpd / "qual.h", {"THING ONE"}
        )
        assert '"THING ONE"' not in bdesc, bdesc

    descriptor = emit_descriptor("File", [c for c in commands if c is not None])
    wrappers = emit_wrappers("File", [c for c in commands if c is not None])
    # The descriptor references every Invoke by address, so it carries
    # forward declarations and can be included before the wrappers.
    for ident in ("CLOSE_FILE_Invoke", "COPY_FILE_Invoke"):
        assert (
            f"static DbpStatus {ident}(const DbpCallContext*, "
            "const DbpValue*, DbpValue*);" in descriptor
        ), ident
    for token in (
        '"CLOSE FILE"',
        '"COPY FILE"',
        '"FILE EXIST"',
        "kDbpVoid",
        "kDbpInt32",
        "Dbp_GetPluginDescriptor",
        "Dbp_InitializePlugin",
        "Dbp_ShutdownPlugin",
    ):
        assert token in descriptor or token in wrappers, token
    assert "?CopyFileA@@YAX_K0@Z" not in wrappers.replace("legacy:", "")
    assert '#include "DbpPluginAbi.h"' not in wrappers
    assert "Requires DbpPluginAbi.h" in wrappers

    # Duplicate keywords ("EXECUTE FILE" x2) must yield unique identifiers
    # referenced consistently by descriptor and wrappers.
    dupes = convert_rc_text_for_test(
        "EXECUTE FILE%SSS%?ExecuteFile@@YAX_K00@Z%Filename, Commandline, Directory\n"
        "EXECUTE FILE%SSSL%?ExecuteFileEx@@YAX_K00H@Z%Filename, Commandline, Directory, Wait Flag\n",
        "File",
    )
    dup_desc, dup_wrap = dupes
    assert "&EXECUTE_FILE_Invoke" in dup_desc
    assert "&EXECUTE_FILE_2_Invoke" in dup_desc
    assert "static DbpStatus EXECUTE_FILE_2_Invoke(" in dup_wrap
    # Zero-arg wrappers must not trigger C4100.
    assert "(void)args;" in dup_wrap or "args[0]" in dup_wrap
    print("self-test: 3 fixtures converted OK")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("rc", nargs="?", help="input .rc file")
    parser.add_argument("plugin", nargs="?", help="plugin name, e.g. File")
    parser.add_argument("--out-dir", default=".", help="output directory")
    parser.add_argument(
        "--impl-header",
        default=None,
        help="plugin impl header (e.g. cfilec.h) used to resolve call names",
    )
    parser.add_argument(
        "--exclude",
        action="append",
        default=[],
        help="keyword to leave legacy-only (repeatable); "
        "for current-object property forms whose user slot never "
        "reaches the callee",
    )
    args = parser.parse_args(argv)

    if args.self_test:
        return self_test()
    if not args.rc or not args.plugin:
        parser.error("rc FILE and PLUGIN name are required (or --self-test)")
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    impl_header = Path(args.impl_header) if args.impl_header else None
    descriptor, wrappers = convert_rc_file(
        Path(args.rc), args.plugin, impl_header, set(args.exclude)
    )
    (out_dir / f"{args.plugin}_descriptor.inc").write_text(descriptor, encoding="utf-8")
    (out_dir / f"{args.plugin}_c_wrappers.inc").write_text(wrappers, encoding="utf-8")
    print(f"wrote {args.plugin}_descriptor.inc + {args.plugin}_c_wrappers.inc")
    return 0


if __name__ == "__main__":
    sys.exit(main())
