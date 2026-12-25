# DBPro Plugin ABI v1 — Stable C Interface to Replace Mangled Exports

- Date: 2026-09-06
- Status: Approved design (user chose full radical replacement)
- Scope: `Dark-Basic-Pro` compiler + runtime host + official SDK plugins
- Replaces: C++ mangled exports, `.rc` string-table command declarations, raw `GlobStruct*` sharing
- Builds on: `2026-07-13-versioned-runtime-bundle-abi-design.md` (RuntimeBundleResolver / PeExportInspector / CoreRuntimeApi)

## 1. Context and problem

Verified against the current tree (all paths relative to `Dark-Basic-Pro/`):

1. Commands are declared as text inside Win32 `.rc` string tables, embedding the MSVC-decorated callee name:
   `COPY FILE%SS%?CopyFileA@@YAX_K0@Z%Source Filename, Destination Filename` (`Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/File/File.rc:120`).
2. The compiler discovers commands by loading each DLL as a datafile and parsing strings via `LoadStringA` (`DBProCompiler/DBPCompiler/InstructionTable.cpp:1515,1525`) then splitting on `%` in `TurnStringIntoCommand` (`:1560`).
3. The runtime links commands by calling `Hook_GetProcAddress(hDLL, "<mangled>")` with the decorated string stored in the compiled EXE command table (`DBProCompiler/DBPCompiler/EXEBlock.cpp:1698`), plus ad-hoc lifecycle lookups:
   `?Constructor@@YAXXZ`, `?ReceiveCoreDataPtr@@YAXPAX@Z`, `?GetGlobPtr@@YAPEAUGlobStruct@@XZ`, `?PassCmdLineHandlerPtr@@YAXPEAX@Z`, etc. (`EXEBlock.cpp:1130,1184,1380`, `CoreRuntimeApi.cpp:33-66`, `RuntimeBundleResolver.cpp:21-41`).
4. Plugin routing in the runtime is a filename `if`-chain (`DBProCompiler/DBPCompiler/EXEBlock.cpp:1189-1323`: `if iequals(pDLLName,"DBProFileDebug.dll") ... g_pGlob->g_File = ...`) over fixed slots `HINSTANCE hDLLMod[256]; bool bDLLTPC[256];` (`EXEBlock.cpp:87-88`).
5. Cross-DLL communication is a single mutable `GlobStruct*` passed via `ReceiveCoreDataPtr`/`PassCoreData`. The struct (`Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/globstruct.h:85-333`) contains dozens of `HINSTANCE` + `bool made` pairs, raw DirectX pointers (`LPDIRECT3DTEXTURE9`), `HWND`, and a `double f64SinTable[262144]` tail. No size, no version, no validation — any field reorder silently breaks every plugin.
6. x64 is already broken by construction: `DWORD (K)` vs `DWORD_PTR (_K)` string-handle truncation. The repo carries a dedicated fixer for exactly this (`tools/rc-audit/rc_audit.py`, `verify_rc_exports.py`, `verify_all_rc_exports.py`), and `tests/test_plugin_*.cpp` resolve exports by hardcoded mangled names (e.g. `?TMEMAvailable@@YAHXZ`, `?FileExist@@YAH_K@Z`).

Consequences: the ABI depends on compiler version, optimization flags, and target arch; renaming a C++ signature changes the wire name; no version negotiation; no error distinguishable from success; TPC (third-party) plugins each reimplement the same fragile handshake.

User decisions (brainstorming, 2026-09-06): full radical replacement, including `GlobStruct` replacement, with commands declared by a C descriptor function (no JSON sidecar, no retained `.rc`).

## 2. Goals

1. One stable C ABI (`extern "C"`, x64 Windows `__cdecl` — the x64 default, undecorated) valid across MSVC versions. Zero decorated exports in new plugins.
2. Single source of truth per plugin: a `Dbp_GetPluginDescriptor()` C function returning a versioned, read-only descriptor table. The `.rc` string table is no longer read by the compiler or runtime.
3. Narrow, versioned host services replacing `GlobStruct`: size + version header, explicit function-pointer table, validation on handshake. No raw `HINSTANCE` graph, no DirectX pointers in the handshake.
4. Central RAII plugin manager replacing `hDLLMod[256]` + filename `if`-chain + scattered `GetProcAddress`.
5. Fail-fast diagnostics: missing export, arch mismatch, ABI version mismatch, and capability mismatch each produce a distinct, actionable error (extending the existing `CoreApiResult` / `RuntimeResult` style).
6. Mechanical migration path: script converts each legacy `.rc` line into a descriptor row + thin `extern "C"` wrapper around the existing C++ implementation.

## 3. Non-goals

- No COM, no `__stdcall` adornments, no C++ exceptions across the boundary, no .NET.
- No multi-version side-by-side loading in v1 (loader rejects mismatched ABI with a clear error instead).
- No change to the DBPro language syntax or `.dba` semantics; only how commands are declared, resolved, and called.
- No change to `DBPAK v2` packaging in this spec.

## 4. Approaches considered

### A. Pure C ABI + descriptor function (chosen)

Each plugin exports exactly three undecorated C symbols (see §5). Commands, lifecycle, and version are described by constant data. Compiler and runtime never spell a mangled name.

- Pros: compiler-independent; `dumpbin /exports` becomes human-readable; version check is one integer compare; works with `PeExportInspector`; trivial to test; thin wrappers keep existing C++ bodies untouched.
- Cons: requires rebuilding every official plugin; legacy TPC DLLs stop loading (accepted by user; migration script covers the mechanical part).

### B. COM-like `QueryInterface` versioning

- Pros: side-by-side versions, language-neutral.
- Cons: refcounting discipline across 30+ legacy codebases, heavier to retrofit, overkill for a flat command table. Rejected.

### C. Hybrid `.def` aliases + JSON manifest sidecar

Keep DLL code, add undecorated aliases via `.def` and describe commands in a `.json` next to the DLL.

- Pros: fastest migration, compiler need not load DLLs.
- Cons: two sources of truth (JSON vs code) that drift; still leaves `GlobStruct` in place unless a second migration follows. Rejected as it postpones the core problem.

## 5. Design

### 5.1 New shared header: `DbpPluginAbi.h`

Single header, C-compatible (`#ifdef __cplusplus extern "C"`), no Windows headers required except for fixed-width integers. Lives next to `globstruct.h` (e.g. `Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/DbpPluginAbi.h`) and is included by both plugins and the compiler.

Key contents (exact field names to be fixed in implementation plan; semantics frozen here):

- `DBP_PLUGIN_ABI_VERSION = 1`, `DBP_PLUGIN_ABI_MAGIC = 'DBPP'`.
- `DbpType`: `Void, Int32, UInt32, Float32, Double64, StringHandle (uint64_t opaque), Bool32`. No `DWORD`/`DWORD_PTR` ambiguity: string handles are always 64-bit (`uint64_t`), color/flag ints are always 32-bit.
- `DbpHostServices`: `{ uint32_t structSize; uint32_t abiVersion; CreateStringFn; DeleteStringFn; ReportErrorFn; GetVariableSpaceFn; ... }`. Only the narrow services plugins actually need (string alloc, error report). No `HINSTANCE`, no DirectX, no window handles. Host fills `structSize = sizeof(...)`; plugin rejects if `structSize < offsetof(required tail)` or `abiVersion != 1`.
- `DbpCommandDesc`: `{ const char* keyword; const char* paramSig; DbpType returnType; uint32_t paramCount; const char* helpText; DbpInvokeFn invoke; }`. `paramSig` reuses the existing compact `L/F/S/B/Y/W/D` letters so `TurnStringIntoCommand` logic maps 1:1, but the decorated third field disappears.
- `DbpPluginDescriptor`: `{ uint32_t magic; uint32_t abiVersion; const char* pluginName; uint32_t pluginVersion; uint32_t commandCount; const DbpCommandDesc* commands; DbpLifecycleFn onLoad; DbpLifecycleFn onUnload; }`.
- Three exports per plugin, all `extern "C" __declspec(dllexport)`:
  1. `const DbpPluginDescriptor* Dbp_GetPluginDescriptor(void);`
  2. `int Dbp_InitializePlugin(const DbpHostServices* host);` (replaces `Constructor` + `ReceiveCoreDataPtr` + `SetErrorHandler` + `PassCoreData` in one validated handshake; returns 0 on success, negative `DbpStatus` on version/size mismatch)
  3. `void Dbp_ShutdownPlugin(void);` (replaces `Destructor`)

`DbpInvokeFn` signature is uniform: `DbpStatus (*)(const DbpCallContext* ctx, DbpValue* args, DbpValue* ret)` where `DbpValue` is a tagged union over `DbpType`. Per-command C++ bodies stay as-is; a generated 5-line wrapper unpacks `args` and forwards to the existing function. This quarantines calling-convention risk in one place per command.

### 5.2 Loader: `PluginManager` (replaces scattered logic)

New class in `DBProCompiler/DBPCompiler/` (e.g. `PluginManager.h/.cpp`), used by both `CInstructionTable` (compile time) and `CEXEBlock` (runtime):

- Owns `std::vector<PluginHandle>` where `PluginHandle` is RAII over `HMODULE` (close on destroy, non-copyable, movable). Loading always goes through `dbp::dll::LoadApplicationDLLW` (`SafeDLLLoading.h`) — no bare `LoadLibrary`.
- `Load(directory)`: enumerates `DBPro*.dll`, checks PE machine == x64 via existing `PeExportInspector`, requires export `Dbp_GetPluginDescriptor` (plain name). Any DLL exposing only `?Constructor@@...` is classified `LegacyIncompatible` and reported with its filename + hint to run the migration script — never loaded as a command source.
- `GetDescriptor(handle)`: `GetProcAddress("Dbp_GetPluginDescriptor")`, null-check → `MissingRequiredExport` error (same shape as `CoreRuntimeApi::Missing`). Validates `magic`, `abiVersion == 1`, `commandCount > 0`, `commands != nullptr`, keywords non-empty and unique.
- Replaces the `hDLLMod[256]` / `bDLLTPC[256]` arrays and the filename `if`-chain: routing becomes `descriptor->pluginName` → handle map plus a keyword → `DbpCommandDesc*` index. No `g_Sprites`/`g_Image`/etc. special cases; official plugins are ordinary descriptors.
- Threading: load phase is single-threaded (as today during compile and EXE init). `PluginManager` is not thread-safe by design; document that `DbpInvokeFn` calls inherit the current single-threaded runtime contract.

### 5.3 Compiler integration (`CInstructionTable`)

- New `LoadCommandsFromDescriptor(category, dllPath, descriptor)`: iterates `commandCount`, calls existing `AddCommandCore2` with (keyword, dllPath, canonical call token, paramSig, returnType...). The canonical call token is no longer a mangled string — it is `pluginName + "!" + keyword` (or the descriptor index), used by the runtime to look up `DbpInvokeFn` without string-mangling round-trips. `TurnStringIntoCommand` stays only as the legacy `.commands`-file fallback until all plugins migrate, then is deleted.
- `ReadRawStringTable` / `LoadStringA` enumeration path is deleted once the last official `.rc` migrates. Until then: if a descriptor exists it wins; else legacy path runs and emits a deprecation warning identifying the DLL.
- Keyword conflicts keep current behavior (ignore duplicates, continue) but now report `pluginName` + `keyword` instead of raw decorated text.

### 5.4 Runtime integration (`CEXEBlock` + `CoreRuntimeApi`)

- `ResolveCoreRuntimeApi` gains a v1-C entry set (`Dbp_GetPluginDescriptor`, `Dbp_InitializePlugin`, `Dbp_ShutdownPlugin`, plus core lifecycle via descriptor) resolved by plain names. Mangled `RESOLVE_REQUIRED` strings for the core become legacy-fallback only during migration, then are removed.
- Reference patching (`pProgramRefPtr` loop around `EXEBlock.cpp:1648-1699`): `Hook_GetProcAddress(hDLL, pStr)` on mangled `pStr` is replaced by descriptor-index lookup: `commandIndex → DbpCommandDesc::invoke`. The compiled command table stores `(pluginId, commandIndex)` instead of a decorated string. Exact encoding (two `uint32_t`s vs one `uint64_t`) is left to the implementation plan; the invariant is that no decorated name is stored in any new EXE.
- Lifecycle order preserved: `Dbp_InitializePlugin(hostServices)` for all plugins → `InitDisplay` → per-plugin `onLoad`. Shutdown reverses. `SecurityCode` / `OptionalSecurityCode` / `GetNumDependencies` / `ReceiveDependenciesHinstance` handshakes (today resolved by mangled names at `EXEBlock.cpp:1389-1418`) are deleted: dependency info, if still needed, becomes fields in `DbpPluginDescriptor` (string array), and the manager passes handles directly — no plugin-to-plugin `HINSTANCE` exchange.
- `GlobStruct` replacement: `DbpHostServices` is the only struct crossing the boundary in v1. Internally the core may still fill a `GlobStruct` for its own legacy code during migration, but plugins never see it. New plugins receive only `DbpHostServices*`. `g_pGlob->g_Xxx` handle graph is deleted with the filename `if`-chain.

### 5.5 String and type mapping (kills the `K` vs `_K` class of bugs)

- DBPro `S` (string) ↔ `uint64_t` opaque handle always. `DbpHostServices::createString/deleteString` own the allocation; plugins never truncate.
- `L` ↔ `int32_t`, `D` (DWORD/color) ↔ `uint32_t`, `F` ↔ `float`, `O`/`R` (double) ↔ `double`, `B` ↔ `int32_t` bool, `Y/W` ↔ sized ints as today but fixed-width in the wrapper.
- The `rc_audit.py` `K`→`_K` fixer becomes obsolete for migrated plugins; keep it running in CI only over unmigrated `.rc` files until deletion.

### 5.6 Migration script

`tools/plugin-migrate/migrate_rc_to_descriptor.py` (new):

- Input: plugin `.rc` + plugin C++ sources. Parses each `"<KEYWORD>%<SIG>%?<mangled>%<help>"` line (same regex as `rc_audit.py ENTRY_RE`).
- Output: `<Plugin>_descriptor.inc` (generated `DbpCommandDesc[]` rows mapping keyword → paramSig → returnType → help) + `<Plugin>_c_wrappers.inc` (one `extern "C"` per-command forwarder + `Dbp_GetPluginDescriptor` + `Dbp_InitializePlugin`/`Dbp_ShutdownPlugin` calling the existing `Constructor`/`Destructor` bodies).
- Verification: after rebuild, `dumpbin /exports` (or `PeExportInspector`) must show the three plain exports and zero `?` exports for that DLL; the existing `verify_all_rc_exports.py` check for that plugin is then retired.

Migration order: Core → System → File → Text → Image/Sprites/Transforms (the three with bespoke Constructor signatures at `EXEBlock.cpp:1199-1230`) → remaining official plugins → delete legacy paths.

### 5.7 Error handling

All failures are typed, following existing `CoreApiResult` / `RuntimeResult` conventions:

- `MissingDescriptorExport(dll)` — DLL has no `Dbp_GetPluginDescriptor`; hint: legacy DLL, run migration.
- `IncompatibleArchitecture(dll, machine)` — reuse `RuntimeBundleResolver` x64 check.
- `AbiVersionMismatch(dll, got, want=1)`.
- `DescriptorValidationFailed(dll, reason)` — bad magic, null table, duplicate keyword.
- `HostServicesRejected(plugin, reason)` — plugin refused `structSize`/`version`.
- Every error carries DLL filename + expected symbol; never a bare `nullptr` continuation (fixes the silent `ReceiveBuffer`-style failure class cited in prior audits).

### 5.8 Testing

- Unit: `PluginManager` load/validate/reject matrix (missing export, bad magic, wrong version, duplicate keyword, x86 image) — no real DLLs needed beyond fixtures + existing `PeExportInspector` fakes.
- Contract: for each migrated plugin, assert plain exports present and no `?` exports (extends `test_runtime_bundle.cpp` / `test_safe_dll_loading.cpp` style).
- Conformance: compile-and-run a `.dba` exercising each migrated plugin's commands (start with File + System, the thinnest surfaces) under `tests/` + Pester conformance harness.
- Negative: old mangled-only DLL is rejected with `MissingDescriptorExport`, not crashed.
- CI: `rc_audit --check` scoped to unmigrated `.rc` only; new plugins are excluded by construction (no decorated names to audit).

## 6. Rollout

1. Land `DbpPluginAbi.h` + `PluginManager` + descriptor-path in compiler/runtime behind descriptor-wins/fallback behavior. No plugin changes yet; all tests green.
2. Migrate Core + File + System; flip their compiler resolution to descriptor-only; keep fallback for the rest.
3. Migrate remaining official plugins in dependency order; each migration deletes its filename special-case in `EXEBlock.cpp`.
4. Delete legacy paths: `ReadRawStringTable`/`LoadStringA` enumeration, mangled `RESOLVE_REQUIRED` set, `hDLLMod[256]`/`bDLLTPC`, filename `if`-chain, `GlobStruct` exposure to plugins, and retire `rc_audit` fixer (keep read-only verifier until then).
5. Update `docs/11_ast_compiler_architecture.md`-style docs that describe the old string-table flow.

## 7. Risks

- TPC breakage is intentional and accepted; mitigation is the migration script + clear error message, not silent fallback.
- The three bespoke Constructors (Sprites/Image/Transforms with `HINSTANCE` params) need hand-written wrappers; the script flags them for manual review.
- `GlobStruct` internal users inside the core must be untangled before the header can be made private; schedule that inside step 3, not upfront.

## 8. Acceptance criteria

- No `GetProcAddress("?...")` string remains in `DBPCompiler/`; no `LoadStringA`-based command discovery; no filename `if`-chain in `EXEBlock.cpp`.
- Every official plugin exports exactly the three plain C symbols; `dumpbin` shows zero `?` exports.
- A clean `DBPCompiler.exe` build compiles a `.dba` using migrated plugins and the produced EXE runs without `rc_audit` fixes.
- Version-mismatched and legacy-only DLLs are rejected with the typed errors from §5.7.

## Addendum (2026-09-06, slice 6): runtime bridge

Decision: v1 call tokens resolve to executable **thunks**, not raw addresses.
`PluginThunk` emits position-dependent Windows-x64 machine code per explicit
`DbpThunkSignature` (≤4 positional int/handle/float/double params): marshal to
`DbpValue[]`, call `DbpInvokeFn(ctx, args, ret)`, convert the return. Shapes
outside the envelope (by-ref out, >4 params) fail closed with typed errors —
never best-effort bytes. `PluginManager::ResolveCommandAddress` keeps the two
worlds disjoint (tokens never reach `GetProcAddress`, legacy names never reach
invoke) for the future `EXEBlock.cpp` reference-patch wiring, which also needs
the pending host-services construction slice before any production token flows.

## Addendum (2026-09-06, slice 7): host services + EXE wiring

- `DbpHostServices` gained an explicit `void* context` (first callback
  parameter, one shared slot): no globals, forward/backward compatible via
  the `structSize` check. `PluginHost` adapts the Core string allocator
  (alloc=size>0 with the handle AS the buffer per `dbReturnString`, release
  with size 0) plus an error sink, all fail-closed and unit-tested with a
  fake core (no DLLs, no globals).
- `CEXEBlock` now owns the v1 state (`PluginManager`, `PluginHostCore`,
  `DbpHostServices`+`DbpCallContext`, RWX thunk pool, all reset in `Clear()`):
  descriptor registration at DLL load (invalid v1 = hard boot error),
  host-services construction once the Core string allocator is known
  (soft-fail with debugger trace until tokens flow), and reference patching
  through `ResolveCommandAddress` with byte-identical legacy diagnostics.
  Thunk emission needs no heap beyond the pool (freed in `Clear()`).
- Deliberately NOT done here: calling `Dbp_InitializePlugin` (lifecycle
  ordering needs its own design) and flipping compiler preference to
  descriptors (gated on the by-ref runtime contract + game-level runs).
  Tokens occur nowhere in production tables yet, so game-boot behavior is
  unchanged; both consuming targets (`dbp_compiler_lib`, `DarkEXE`) build.
