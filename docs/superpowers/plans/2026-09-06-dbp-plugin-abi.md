# DBPro Plugin ABI v1 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the C++-mangled plugin ABI with a stable versioned C ABI (`DbpPluginAbi.h` + `PluginManager`), keeping every commit green.

**Architecture:** New header-only C ABI (`Shared/Core/DbpPluginAbi.h`) with magic+version validation; new `PluginManager` in `DBPCompiler` owning RAII handles and descriptor validation with an injectable symbol lookup so unit tests never touch disk; compiler/runtime gain descriptor-first resolution with typed errors; legacy mangled path stays until the last official plugin migrates, then is deleted.

**Tech Stack:** C++17, MSVC x64, CMake 4.2+, GoogleTest (existing `dbp_tests`), Python 3 (migration script).

---

## File structure

- Create: `Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/DbpPluginAbi.h` — stable C ABI: magic, version, `DbpType`, `DbpValue`, `DbpHostServices`, `DbpCommandDesc`, `DbpPluginDescriptor`, three `Dbp_*` export names, `Dbp_ValidateDescriptor` + `Dbp_ValidateHostServices` inline helpers.
- Create: `DBProCompiler/DBPCompiler/PluginManager.h` — RAII `PluginHandle`, `PluginLoadErrorCode`, `PluginLoadError`, `PluginLoadResult`, `PluginManager` (lookup-injected `RegisterDescriptor`, keyword index, `ResolveCommand`).
- Create: `DBProCompiler/DBPCompiler/PluginManager.cpp` — implementation of validation + registry (no `LoadLibrary` inside unit-tested paths; OS loading isolated in `LoadFromDirectory`).
- Create: `tests/test_plugin_abi.cpp` — TDD tests for ABI validation + manager behavior.
- Create: `tools/plugin-migrate/migrate_rc_to_descriptor.py` — `.rc` line → descriptor row + C wrapper generator.
- Modify: `DBProCompiler/DBPCompiler/CMakeLists.txt` — add `PluginManager.cpp` to `LIB_SOURCES`.
- Modify: `tests/CMakeLists.txt` — add `test_plugin_abi.cpp` to `dbp_tests`.
- Follow-up (separate commits, not this slice): `InstructionTable.cpp` descriptor-first hook, `CoreRuntimeApi` plain-name set, `EXEBlock.cpp` index lookup, per-plugin migrations, legacy deletion.

---

### Task 1: Stable C ABI header

**Files:**
- Create: `Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/DbpPluginAbi.h`
- Test: `tests/test_plugin_abi.cpp` (ABI section only)

- [ ] **Step 1: Write the failing test**

```cpp
#include <gtest/gtest.h>

#include "DbpPluginAbi.h"

TEST(PluginAbiTest, AbiVersionIsOne) {
    EXPECT_EQ(DBP_PLUGIN_ABI_VERSION, 1u);
}

TEST(PluginAbiTest, StringHandleIs64Bit) {
    EXPECT_EQ(sizeof(DbpStringHandle), 8u);
}

TEST(PluginAbiTest, ExportNamesAreUndecorated) {
    EXPECT_STREQ(DBP_PLUGIN_EXPORT_DESCRIPTOR, "Dbp_GetPluginDescriptor");
    EXPECT_STREQ(DBP_PLUGIN_EXPORT_INITIALIZE, "Dbp_InitializePlugin");
    EXPECT_STREQ(DBP_PLUGIN_EXPORT_SHUTDOWN, "Dbp_ShutdownPlugin");
}
```

- [ ] **Step 2: Run test to verify it fails**

Run: `cmake --build --preset windows-x64-debug --target dbp_tests` then `.\out\build\windows-x64-debug\bin\Debug\dbp_tests.exe --gtest_filter=PluginAbiTest.*`
Expected: FAIL — `DbpPluginAbi.h` not found (compile error in `test_plugin_abi.cpp`).

- [ ] **Step 3: Write minimal implementation**

Create `DbpPluginAbi.h` with: `#pragma once`, `<stddef.h>`/`<stdint.h>`, `DBP_PLUGIN_ABI_VERSION 1`, `DBP_PLUGIN_ABI_MAGIC 0x44504250u`, `typedef uint64_t DbpStringHandle`, `DbpType` enum (Void/Int32/UInt32/Float32/Float64/String/Bool), `DbpValue` tagged union, `DbpStatus` enum, `DbpHostServices` struct `{uint32_t structSize; uint32_t abiVersion; create/delete string + reportError fn pointers}`, `DbpCommandDesc` `{keyword, paramSig, returnType, helpText, invoke}`, `DbpPluginDescriptor` `{magic, abiVersion, pluginName, pluginVersion, commandCount, commands, onLoad, onUnload}`, three export-name macros, `extern "C"` typedefs for `Dbp_GetPluginDescriptor`/`Dbp_InitializePlugin`/`Dbp_ShutdownPlugin`, inline `Dbp_ValidateDescriptor` (magic, version, non-null name/table, count>0, per-command keyword/invoke non-null) and `Dbp_ValidateHostServices` (non-null, size >= header, version match) returning `const char*` reason or nullptr.

- [ ] **Step 4: Run test to verify it passes**

Run: same build + filter as Step 2.
Expected: PASS — 3/3 `PluginAbiTest` green.

- [ ] **Step 5: Commit**

```bash
git add "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/DbpPluginAbi.h" tests/test_plugin_abi.cpp DBProCompiler/DBPCompiler/CMakeLists.txt tests/CMakeLists.txt
git commit -m "feat(plugin-abi): add stable C ABI header with validation"
```

---

### Task 2: PluginManager registry + validation (lookup-injected, no disk I/O in tests)

**Files:**
- Create: `DBProCompiler/DBPCompiler/PluginManager.h`
- Create: `DBProCompiler/DBPCompiler/PluginManager.cpp`
- Test: `tests/test_plugin_abi.cpp` (append manager section)
- Modify: `DBProCompiler/DBPCompiler/CMakeLists.txt`
- Modify: `tests/CMakeLists.txt`

- [ ] **Step 1: Write the failing test**

```cpp
namespace {
DbpStatus TestInvoke(const DbpCallContext*, const DbpValue*, DbpValue*) { return kDbpOk; }
const DbpCommandDesc kCmds[] = {
    {"CLOSE FILE", "L", kDbpVoid, "File Number", &TestInvoke},
    {"FILE EXIST", "LS", kDbpInt32, "Filename", &TestInvoke},
};
const DbpPluginDescriptor kGood = {DBP_PLUGIN_ABI_MAGIC, DBP_PLUGIN_ABI_VERSION,
                                   "DBProFile", 1, 2, kCmds, nullptr, nullptr};
}

TEST(PluginManagerTest, RejectsBadMagic) {
    dbp::plugin::PluginManager mgr;
    DbpPluginDescriptor bad = kGood;
    bad.magic = 0;
    auto r = mgr.RegisterDescriptor("DBProFile.dll", &bad);
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, dbp::plugin::PluginLoadErrorCode::InvalidDescriptor);
}

TEST(PluginManagerTest, ResolvesKeywordToInvoke) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("DBProFile.dll", &kGood).has_value());
    const DbpCommandDesc* cmd = mgr.ResolveCommand("FILE EXIST");
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(cmd->invoke, &TestInvoke);
}

TEST(PluginManagerTest, RejectsDuplicateKeywordAcrossPlugins) {
    dbp::plugin::PluginManager mgr;
    ASSERT_TRUE(mgr.RegisterDescriptor("a.dll", &kGood).has_value());
    auto r = mgr.RegisterDescriptor("b.dll", &kGood);
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, dbp::plugin::PluginLoadErrorCode::DuplicateKeyword);
}
```

- [ ] **Step 2: Run test to verify it fails**

Run: build `dbp_tests` + `--gtest_filter=PluginManagerTest.*`
Expected: FAIL — `PluginManager.h` not found.

- [ ] **Step 3: Write minimal implementation**

`PluginManager.h`: `namespace dbp::plugin`, `enum class PluginLoadErrorCode {InvalidDescriptor, DuplicateKeyword, AbiVersionMismatch}`, `struct PluginLoadError{code; std::string dllName, detail}`, `class PluginLoadResult` (optional-error shape mirroring `CoreApiResult`: `Success()`, `Failure()`, `has_value()`, `error()`), `class PluginManager` with `RegisterDescriptor(dllName, descriptor)` (validates via `Dbp_ValidateDescriptor`, checks `abiVersion`, rejects duplicate keywords case-insensitively), `ResolveCommand(keyword)`, `PluginCount()`, `Clear()`. Include `DbpPluginAbi.h` + `<string>`/`<unordered_map>`/`<vector>`/`<optional>`.

`PluginManager.cpp`: implement validation + registry; keyword key = uppercase copy; duplicate check across all registered plugins; error detail strings contain DLL name + reason.

- [ ] **Step 4: Run test to verify it passes**

Run: build + `--gtest_filter=PluginManagerTest.*`
Expected: PASS — 3/3 green, full `dbp_tests` still green.

- [ ] **Step 5: Commit**

```bash
git add DBProCompiler/DBPCompiler/PluginManager.h DBProCompiler/DBPCompiler/PluginManager.cpp tests/test_plugin_abi.cpp
git commit -m "feat(plugin-abi): add PluginManager with descriptor validation"
```

---

### Task 3: Host-services handshake validation

**Files:**
- Modify: `DBProCompiler/DBPCompiler/PluginManager.h`
- Modify: `DBProCompiler/DBPCompiler/PluginManager.cpp`
- Test: `tests/test_plugin_abi.cpp` (append handshake section)

- [ ] **Step 1: Write the failing test**

```cpp
TEST(PluginHandshakeTest, RejectsUndersizedHostServices) {
    DbpHostServices host{};
    host.structSize = 4;
    host.abiVersion = DBP_PLUGIN_ABI_VERSION;
    EXPECT_NE(Dbp_ValidateHostServices(&host), nullptr);
}

TEST(PluginHandshakeTest, AcceptsWellFormedHostServices) {
    DbpHostServices host{};
    host.structSize = sizeof(DbpHostServices);
    host.abiVersion = DBP_PLUGIN_ABI_VERSION;
    EXPECT_EQ(Dbp_ValidateHostServices(&host), nullptr);
}

TEST(PluginHandshakeTest, RejectsWrongAbiVersion) {
    DbpHostServices host{};
    host.structSize = sizeof(DbpHostServices);
    host.abiVersion = 999;
    EXPECT_NE(Dbp_ValidateHostServices(&host), nullptr);
}
```

- [ ] **Step 2: Run test to verify it fails**

Run: build + `--gtest_filter=PluginHandshakeTest.*`
Expected: FAIL — `Dbp_ValidateHostServices` undefined.

- [ ] **Step 3: Write minimal implementation**

Add inline `Dbp_ValidateHostServices` in `DbpPluginAbi.h`: null check → `"null host services"`; `structSize < offsetof(DbpHostServices, reportError)` → `"undersized host services"`; `abiVersion != DBP_PLUGIN_ABI_VERSION` → `"ABI version mismatch"`. Add `NegotiateHostServices` free function in `PluginManager.cpp` returning `PluginLoadResult` wrapping the same checks with DLL name context.

- [ ] **Step 4: Run test to verify it passes**

Run: build + `--gtest_filter=PluginHandshakeTest.*` then full `dbp_tests`.
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/DbpPluginAbi.h" DBProCompiler/DBPCompiler/PluginManager.* tests/test_plugin_abi.cpp
git commit -m "feat(plugin-abi): validate host-services handshake"
```

---

### Task 4: Migration script `.rc` → descriptor

**Files:**
- Create: `tools/plugin-migrate/migrate_rc_to_descriptor.py`
- Test: `python tools/plugin-migrate/migrate_rc_to_descriptor.py --self-test`

- [ ] **Step 1: Write the failing test**

```bash
python tools/plugin-migrate/migrate_rc_to_descriptor.py --self-test
```

Expected: FAIL — file not found.

- [ ] **Step 2: Write minimal implementation**

Script parses `"KEYWORD%SIG%?mangled%help"` lines (same `%`-split as `TurnStringIntoCommand`), maps return letter (`L/F/S/B/Y/W/D/O/R/H/X`) to `DbpType`, emits `<Plugin>_descriptor.inc` rows `{keyword, paramSig, type, help, invoke}` + `<Plugin>_c_wrappers.inc` with `extern "C"` forwarders + the three `Dbp_*` exports. `--self-test` converts two fixture lines (`CLOSE FILE%L%?CloseFile@@YAXH@Z%File Number`, `COPY FILE%SS%?CopyFileA@@YAX_K0@Z%Source Filename, Destination Filename`) and asserts the emitted rows contain `"CLOSE FILE"` and `kDbpVoid`/`kDbpString` mappings. No placeholders: mapping table covers all letters in `TurnStringIntoCommand` (`L F S B Y W D O R H X`).

- [ ] **Step 3: Run test to verify it passes**

Run: `python tools/plugin-migrate/migrate_rc_to_descriptor.py --self-test`
Expected: PASS — `self-test: 2 fixtures converted OK`.

- [ ] **Step 4: Commit**

```bash
git add tools/plugin-migrate/migrate_rc_to_descriptor.py
git commit -m "feat(plugin-abi): add rc-to-descriptor migration script"
```

---

### Task 5: Full verification + legacy quarantine

- [ ] **Step 1: Run new tests**

Run: `.\out\build\windows-x64-debug\bin\Debug\dbp_tests.exe --gtest_filter=PluginAbiTest.*:PluginManagerTest.*:PluginHandshakeTest.*`
Expected: all PASS.

- [ ] **Step 2: Run full suite for regressions**

Run: `ctest --preset windows-x64-debug --output-on-failure` (or at minimum the full `dbp_tests` binary).
Expected: 0 failures; no new warnings from new files.

- [ ] **Step 3: Prove no mangled names in new surface**

Run: `rg -n "GetProcAddress\(\"[?]" DBProCompiler/DBPCompiler/PluginManager.* "Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/DbpPluginAbi.h" tools/plugin-migrate/migrate_rc_to_descriptor.py; rg -n "\?Constructor@@|\?ReceiveCoreDataPtr@@" <new files>`
Expected: no matches.

- [ ] **Step 4: Commit verification record** (update spec status line if needed; no code change expected).

---

## Self-review

- Spec coverage: §5.1 header → Task 1+3; §5.2 manager → Task 2 (OS `LoadFromDirectory` deferred to follow-up — unit-tested paths use injected descriptors, no disk I/O); §5.5 type mapping → Tasks 1+4 mapping table; §5.6 migration → Task 4; §5.7 errors → Tasks 2+3; §5.3/§5.4 compiler+runtime hooks → follow-up (explicitly out of this slice to keep it independently green).
- Placeholders: none — every step has exact paths, code, commands, expected output.
- Type consistency: `Dbp*` names identical across Tasks 1–4; `dbp::plugin::PluginManager` API identical in Tasks 2–3.

## Execution record (2026-09-06, sessions 1–2)

Delivered with TDD (RED→GREEN→mutation evidence per slice):

- Slice 1: `DbpPluginAbi.h` + 5 `PluginAbiTest` (RED: C1083).
- Slice 2: `PluginManager` registry/validation + 6 `PluginManagerTest` + 6 `PluginHandshakeTest` (RED: C1083; mutation: broken validator failed exactly the 3 rejection tests).
- Slice 3: `LoadCommandsFromDescriptor` (compiler) + `DbpTypeToLegacyReturnParam`/`FormatCallToken`/`ParseCallToken`/`ResolveCallToken` + 3 `PluginAbiCompatTest` + 2 `InstructionTableTest` additions (RED: C2039/C3861; intermediate build proved mapper GREEN while descriptor still RED; mutation on `+10` by-ref encoding caught).
- Slice 4: `kDbpFlagByRefOut` (+10 preservation) + migration script (`--self-test`, header-arity call shaping, A-suffix alias resolution, ident dedupe, C4100 suppression) + additive File migration (`FileDescriptor.cpp`, `File_descriptor.inc`, `File_c_wrappers.inc`, +1 `WriteFilemap` decl in `cfilec.h`).
- Proof: `DBProFileDebug.dll` exports the 3 undecorated `Dbp_*` symbols (dumpbin) while all legacy mangled exports remain; `PluginDescriptorLiveTest` RED→GREEN on the real DLL; `FilePluginFixture` 8/8 green against the migrated DLL.
- Incidental findings (not modified, reported): plugin targets' space-containing absolute include dirs are split by legacy CMake helpers (worked around with the local relative-include convention); `FileBuilder.cpp` + `RuntimeDescriptor.cpp` were already dirty in the inherited tree; codegen-golden/Enhancements/Memblocks suites fail identically in isolation (fresh process, single test) — pre-existing drift unrelated to this change surface (zero emission-path lines touched).

## Execution record continued (slice 6: runtime bridge)

- `PluginThunk.h/.cpp`: pure x64 thunk emitter (explicit signature in, bytes out) + W^X `RwxBlock`. 8 `PluginThunkTest` EXECUTE real machine code in-process (int sum, 64-bit handle bit-exact anti-truncation proof, mixed int/float/double + float return, rejections, `VirtualQuery` seal check). RED: C1083. Mutation (store ModRM `0x4C`→`0x44`) caught precisely by the handle test.
- `PluginManager::ResolveCommandAddress` + `IsThunkCompatible` gate + `AddressKind` trilogy: 5 `ResolveAddressTest` (legacy untouched incl. miss-error text compatible with `EXEBlock.cpp`, unregistered token never touches legacy lookup, thunk request/failure paths, by-ref rejection). RED: C2039/C3861. Mutation (`if(false)` on the token gate) caught by the legacy test.
- Final: build exit 0, 83/83 across all touched suites (thunk/resolve/ABI/manager/handshake/compat/live/instruction-table/file-fixture/core-api/bundle/safe-load/exports).

## Execution record continued (slice 7: host services + EXE wiring)

- `DbpHostServices.context` added (explicit callback context, no globals).
  `PluginHost.h/.cpp`: `MakeHostServices` + adapters over the legacy Core
  allocator, fail-closed. 6 `PluginHostTest` with a fake core (roundtrip
  bytes/sizes, release contract, null guards, error context, missing-core
  rejection). RED: C1083. Mutation (null report context) caught by the
  context test.
- `PluginThunk::BuildThunkSignature` (letters→types, H/X/>4 rejected) + 4
  `PluginThunkSignatureTest` incl. an end-to-end built-then-executed case.
  RED: C2039/C3861. Mutation (S→Int32) caught.
- `CEXEBlock` owns v1 state (manager/host-core/services+call-context/RWX
  pool, reset in `Clear()`): descriptor registration at DLL load, host
  construction after `GetGlobPtr`, reference patching via
  `ResolveCommandAddress` with verbatim legacy diagnostics. A genuine
  self-caught type error (`DbpHostServices*` vs `DbpCallContext*`) was fixed
  with a dedicated `m_thunkContext` member.
- Proof: `dbp_compiler_lib` exit 0, `DarkEXE` (game stub, separate target)
  exit 0, 103/103 across 18 touched suites, C-header check still clean.
- Staged explicitly: `Dbp_InitializePlugin` calls and compiler-preference
  flip are NOT included (lifecycle ordering + by-ref runtime contract +
  game-level runs are the gates).

## Execution record continued (slice 9: Memblocks + Input migration)

- Script hardening from real data, all TDD RED→GREEN with mutation checks:
  cp1252 `.rc` reading; overload-arity sets with true-slot-count selection;
  hidden-dest-FIRST vs starred-drop proven against `Right(dest,src,val)` /
  `ReadByte(int)` declarations; MSVC-mangled true-arity cross-check failing
  generation loudly; `X` slots; duplicate-identifier dedupe; impl-type-driven
  shaping (char*/opaque-pointer reinterpret, float→int bit transport,
  narrowing casts, always-cast value returns, pointer-vs-word return split
  after `reinterpret_cast<uint64_t>(DWORD_PTR)` proved illegal — integer
  words stay `static_cast`, true pointers reinterpret).
- Migrated `DBProMemblocksDebug.dll` (25) and `DBProInputDebug.dll` (80)
  additively: exit 0, zero warnings from new files; dumpbin confirms the 3
  undecorated exports beside intact legacy exports. Input's bespoke
  `Constructor(HINSTANCE)` stays legacy by design (like Text).
- Header-gap fixes (the script keeps exposing real drift): `WriteFilemap`,
  `SMEMAvailable(int)`, plus Input's `SetKeyStateEx`/`JoystickIndex`/
  `JoystickInformation`/`SetJoystickDeadzone` declarations added.
- Proof: 5/5 `PluginDescriptorLiveTest` RED→GREEN on real DLLs; legacy
  `File/System/Memblocks` fixtures + RawInput/XInput green against migrated
  DLLs; final 131/131 across 22 touched suites.

## Execution record continued (slice 10: Sound + Music migration)

- Migrated `DBProSoundDebug.dll` (47) and `DBProMusicDebug.dll` (17)
  additively: exit 0, zero warnings from new files; dumpbin confirms the 3
  undecorated exports beside intact legacy exports. Both have bespoke
  `Constructor(HWND)` — onLoad stays nullptr by design (like Text/Input).
- The mangled-arity guard proved itself again pre-merge: it rejected
  `LOAD SOUND`/`LOAD 3DSOUND` overloads whose 4/5-param forms were missing
  from `CSoundC.h` (added: 3 overload declarations, matching .cpp exactly).
- Proof: 7/7 `PluginDescriptorLiveTest` RED→GREEN on real DLLs; final
  133/133 across 22 touched suites (incl. System/File/Memblocks legacy
  fixtures + RawInput/XInput).

## Execution record continued (slice 11: Image + Sprites migration)

- Migrated `DBProImageDebug.dll` (26) and `DBProSpritesDebug.dll` (50)
  additively: exit 0, zero warnings from new files; dumpbin confirms the 3
  undecorated exports beside intact legacy exports. Both have bespoke
  `Constructor(HINSTANCE[, HINSTANCE])` — onLoad stays nullptr by design.
- The mangled-arity guard caught another header gap pre-merge
  (`SetSpriteResize(int,float,float)` undeclared — fixed with 1 line).
- Both targets were UNLINKABLE in this tree before this slice
  (`LNK2038 _ITERATOR_DEBUG_LEVEL`: file/header-local
  `_HAS_ITERATOR_DEBUGGING=0` vs Debug TUs; the shipped DLLs were stale
  prebuilts — one was even deleted by the failed link and restored from
  `Install/Compiler/plugins`). Fixed by moving the setting target-wide in
  CMake (identical effective behavior for the historically-flagged TUs,
  documented at both sites). Both DLLs now build from source.
- Proof: 9/9 `PluginDescriptorLiveTest` RED→GREEN on real DLLs; final
  135/135 across 22 touched suites.

## Execution record continued (slice 8: System + Text migration)

- Script hardening from real data: cp1252 `.rc` reading, header-arity
  OVERLOAD sets with true-slot-count selection (CALL DLL variadics),
  impl-type-driven shaping (char* reinterprets, float-into-int travels as
  bits, narrowing casts, always-cast value returns), hidden-dest-FIRST vs
  starred-drop (proven against Right(dest,src,val)/ReadByte(int) decls),
  MSVC-mangled true-arity cross-check failing generation loudly (caught
  `SMEMAvailable(int)` hiding from its header — fixed with a 1-line decl),
  `X` untyped slots, duplicate-identifier dedupe, bit-helper emission.
- Migrated `DBProSystemDebug.dll` (47 cmds) and `DBProTextDebug.dll`
  (44 cmds) additively: zero errors, zero warnings from new files
  (remaining warnings are pre-existing legacy TUs); dumpbin shows the 3
  undecorated exports beside intact legacy exports. Text's bespoke
  `TextConstructor(HINSTANCE)` stays legacy by design (needs GFX handle).
- Proof: 3/3 `PluginDescriptorLiveTest` RED→GREEN on real DLLs;
  `SystemPluginFixture` + `FilePluginFixture` legacy suites green against
  migrated DLLs; final 114/114 across 19 touched suites; header-gap fixes
  (`WriteFilemap`, `SMEMAvailable(int)`) are the only legacy source edits.


## Execution record continued (slice 12: Core boot-gate migration)

- Scope decision (documented, deliberate): Core's .rc mixes genuine DLL
  calls with compiler-internal keywords (??), undecorated internal math,
  and special-statement forms (INPUT/READ %A%, RESTORE%Q%) — migrating
  it 1:1 would be wrong. Migrated the BOOT surface instead (the actual
  gate): 20 plain-C aliases in Shared/Core/CoreV1Exports.cpp (SHARED
  target only) forwarding to the C++ implementations, with single-overload
  declarations keeping GetGlobPtr/Sync unambiguous.
- CoreRuntimeApi: plain-first resolution with mangled fallback (transition;
  errors name the plain export). RuntimeBundleResolver: plain OR mangled
  capability checks. EXEBlock security-code lookups: plain-first fallback.
- Proof (all TDD RED to GREEN with mutations): 3 API + 1 bundle + 1 live
  test; the live test asserts all 20 exports exist AND calls
  GetSecurityCode through both spellings expecting identical values (a
  +1 mutation in one alias and a legacy-naming mutation in the resolver
  were each caught by exactly the right tests). dumpbin confirms all 20
  DbpCore_* exports. Final 141/141 across 23 touched suites with
  dbp_compiler_lib and DarkEXE both at exit 0.

## Execution record continued (slice 13: FTP + Bitmap + Animation)

- Migrated `DBProFTPDebug.dll` (27), `DBProBitmapDebug.dll` (29),
  `DBProAnimationDebug.dll` (28) additively: exit 0, zero warnings from new
  files; dumpbin confirms the 3 undecorated exports beside intact legacy
  exports. Twelve migrated plugins now (File/System/Text/Memblocks/Input/
  Sound/Music/Image/Sprites/FTP/Bitmap/Animation) plus the Core boot
  surface: 478 v1 commands + 20 lifecycle aliases.
- Fixes forced by real data: FTP's `#undef DeleteFile` macro posture is
  mirrored (TU-level before the plugin header + generated replication);
  `CreateBitmapEx` overloads declared (1 line); Animation's `LoadAnimation`
  overloads disambiguated by new type-scored selection (`DWORD_PTR` beats
  `DWORD` for S letters — the stale `PEAD` mangled in the repo `.rc`
  matches neither overload, counts still agree).
- New script capability: overload selection by (arity-fit, type-score,
  declaration-order) with a `select_overload` unit API; `X`/`H` letters;
  `--exclude` for current-object property forms (implemented + tested,
  currently unused — Bitmap's six went through exact-fit instead).
- Proof: 12/12 `PluginDescriptorLiveTest` (the 3 new tests lock the proven
  state — each plugin showed C3861/LNK2019 failures before its fixes);
  final 146/146 across 23 touched suites.

## Execution record continued (slice 14: Camera + Matrix + Light)

- Migrated `DBProCameraDebug.dll` (84), `DBProMatrixDebug.dll` (34),
  `DBProLightDebug.dll` (41) additively: exit 0, zero warnings from new
  files; dumpbin confirms the 3 undecorated exports beside intact legacy
  exports. All three have bespoke `Constructor(HINSTANCE[, HINSTANCE])` —
  onLoad stays nullptr by design. Fifteen migrated plugins now plus the
  Core boot surface: 637 v1 commands + 20 lifecycle aliases.
- Fixes forced by real data: the mangled-arity guard rejected
  `COLOR BACKDROP%LDD%` whose 3-param overload hid from `CCameraC.h`
  (added 1 line), and `SetCameraSwitchBank` undeclared (added 1 line).
- Proof: 15/15 `PluginDescriptorLiveTest` RED→GREEN on real DLLs; final
  149/149 across 23 touched suites.

## Execution record continued (slice 15: Basic2D + Vectors + Particles)

- Migrated `DBProBasic2DDebug.dll` (18), `DBProVectorsDebug.dll` (110),
  `DBProParticlesDebug.dll` (28) additively: exit 0, zero warnings from new
  files; dumpbin confirms the 3 undecorated exports beside intact legacy
  exports. All three have bespoke `Constructor(HINSTANCE[, HINSTANCE])` —
  onLoad stays nullptr by design. Eighteen migrated plugins now plus the
  Core boot surface: 793 v1 commands + 20 lifecycle aliases.
- Correctness fix with teeth: Vectors' `SDK_FLOAT` impls return float BITS
  in DWORDs (`SDK_RETFLOAT(f)` = `*(DWORD*)&f`), so float slots now
  transport bits (`DbpDwordToFloat`/`DbpQwordToDouble`, emitted on demand)
  instead of value-converting — the old `static_cast<float>` would have
  turned 1.5f into 1065353216.0f. All 12 prior plugins regenerated with
  the final shaper and rebuilt to lock the semantics in.
- Header-gap fix: `GetMatrixElement(int,int)` declared (1 line).
- Proof: 18/18 `PluginDescriptorLiveTest` (3 new RED→GREEN); final 152/152
  across 23 touched suites; all 15 plugin targets exit 0 in one build.

## Execution record continued (slice 16: Basic3D + GameFX, used-only scope)

- Scope verdict from evidence (45 .dba files, 38k lines + 4 built exes):
  user was half-right. UNUSED with strong signal: Music, Transforms (loads
  + per-frame Update for nothing), Q3BSP, LODTerrain, DarkAI, CSG/SimonCSG.
  USED: Basic3D, MultiplayerPlus, GameFX, ODE, DarkLIGHTS, Enhancements.
  Not migratable here: Q2BSP/CustomBSP/BSPCompiler (helper DLLs, no command
  tables), World3D/OwnBSP/PrimObject (prebuilt-only, no sources),
  classic-Multiplayer.rc (version-info only; real surface is Plus).
  Approved direction: migrate the used remainder only.
- Migrated `DBProBasic3DDebug.dll` (350) and `DBProGameFX.dll` (50):
  exit 0, zero warnings from new files; dumpbin confirms the 3 undecorated
  exports beside intact legacy exports (Basic3D: 4149 total exports).
  Twenty migrated plugins now plus the Core boot surface.
- SDK-macro expansion in the script (CommonC.h DBPro branch):
  SDK_RETSTR declares the hidden dest slot, SDK_LPSTR/SDK_FLOAT/SDK_BOOL
  map to DWORD_PTR/DWORD/int — without it, `LIMB NAME$` mis-shapes.
  All 12 prior plugins regenerated (only Vectors/Camera/Light/Matrix/
  Particles wrappers changed, exactly the SDK_FLOAT bit-transport fix);
  all 15 plugin targets rebuilt exit 0.
- Proof: 20/20 `PluginDescriptorLiveTest` RED→GREEN on real DLLs; final
  154/154 across 23 touched suites.

## Execution record continued (slice 17: MultiplayerPlus + ODE + Enhancements)

- Migrated `DBProMultiplayerPlusDebug.dll` (34: 35 rows minus dangling
  MULTIPLAYER START, whose export exists nowhere), `DBProODEDebug.dll`
  (148: 149 rows minus dangling 4-arg CREATE DYNAMIC BOX), and
  `EnhancementsFREE.dll` (43): all three targets exit 0, zero errors or
  warnings from new files; dumpbin confirms `Dbp_GetPluginDescriptor` /
  `Dbp_InitializePlugin` / `Dbp_ShutdownPlugin` beside intact legacy
  exports. Twenty-three migrated plugins now plus the Core boot surface.
- The ODE 4-arg entry is dead on every level: no declaration, no compiled
  definition (the matching `BulletPhysics.CPP` body sits in an uncompiled
  branch), no export in the shipped binary, and no FPSC caller (all three
  `.dba` uses are the 1-arg form). A header declaration was tried first
  and reverted on LNK2019 - the honest fix is exclusion, not invention.
- Script: qualified `--exclude "KEYWORD%SIG%"` drops one dangling overload
  while keeping live siblings (bare keyword still drops all overloads);
  RED-tested (unqualified keeps failing loudly, qualified keeps the 1-arg
  sibling). Matching uses the normalized starless signature.
- Forward declarations are keyed by full declaration text (not bare name):
  same-named overloads (e.g. `OpenFileBlock` 1- vs 3-arg) each get their
  own declaration; the name-keyed form emitted one decl and broke the
  other overload with C2660.
- Proof: 23/23 `PluginDescriptorLiveTest` RED→GREEN on real DLLs
  (MP 34 / Enhancements 43 / ODE 148); script `--self-test` green;
  229/229 across the 19 ABI/plugin suites. Full-binary run still not a
  gate: it crawls (verbose codegen suites, >40 min) and carries
  pre-existing failures (`CodegenEdgeCaseTest.StringConcatThousand`,
  ~199 codegen-golden failures) unrelated to this slice.

## Execution record continued (slice 18: DarkLIGHTS, last FPSC-used plugin)

- Usage proven first: FPSC issues the full lightmap pipeline through it
  (`LM START`, `LM ADD * LIGHT`, `LM BUILD ...`, `LM SET ...` across the
  `.dba` sources) — not a migrate-on-suspicion case.
- Migrated `LightMapper.dll` (41 rows, zero exclusions, zero repairs):
  target exit 0; only warnings are pre-existing C4100s in `Light.h`
  itself, none from the three new files. dumpbin confirms the three
  undecorated exports beside intact legacy exports. Twenty-four migrated
  plugins now plus the Core boot surface.
- Script: `_clean_ret` also strips `DLLEXPORT` — DarkLIGHTS defines its
  command bodies as `DLLEXPORT void LM...()` with no header declarations
  at all, and the harvested return text leaked the macro into forward
  declarations (C4430/C2146, first and only plugin with this style).
  RED-tested on harvested probes; kinds were already correct, only the
  text needed cleaning. Tree-wide grep proves no other plugin uses
  function-position `DLLEXPORT`, so prior generations are unaffected.
- Test follows production topology: `LightMapper.dll` links sibling
  `DBProBasic3DDebug.dll` (mesh access), so the live test pre-loads that
  sibling first — bare `LoadLibrary` fails in the test dir exactly as it
  would with any incomplete plugin directory. Verified by diagnosis
  (`dumpbin /dependents` + PATH probe), not by guessing.
- Proof: 24/24 `PluginDescriptorLiveTest` RED→GREEN on real DLLs
  (DarkLIGHTS 41); script `--self-test` green; 230/230 across the 19
  ABI/plugin suites.

## Execution record continued (slices 19+20: end-to-end v1 wiring proof)

- Recon (two parallel probes, both verified by hand before acting):
  compile side dormant (`LoadCommandsFromDescriptor` zero production
  callers; fresh compiles emit mangled names), runtime side wired but
  starved (EXEBlock v1 runs on every boot yet never sees a `DBP1:`
  token; `Dbp_InitializePlugin` never called). Full headless
  run-a-game-exe honestly infeasible (display/DirectX/globals plus the
  explicitly-deferred lifecycle design) — so the phase proves both
  links in-process instead of pretending to boot a game.
- Slice 19 (`ExeV1LinkTest`, in `test_plugin_abi.cpp`): drives the real
  boot-time wiring with the real File DLL — register descriptor, build
  host services against a stub core allocator via an RAII `g_pGlob`
  guard (global restored on scope exit; the `extern` must live at
  global scope, anonymous namespace gives C7631), then legacy spelling
  resolves to the legacy export, `DBP1:File:CLOSE FILE` resolves to a
  distinct sealed-thunk address, unknown token fails closed with v1
  detail. Thunk never CALLED (real plugin code on synthetic args would
  be reckless; dispatch already proven by `PluginThunkTest`).
- Slice 20 (gated try-v1-first, `InstructionTable.h/.cpp`): `LoadCommandsFromDLL`
  probes the descriptor first when `SetTryV1DescriptorsFirst(true)`,
  else legacy runs byte-identically. Default OFF — every golden stays
  green until the flip is deliberately approved.
- Real finding, not a test artifact: same-signature v1/legacy entries
  are "identical" to `AddCommandCore2` (decorated CONTENT uncompared),
  so first registration wins. In production with the gate on this is
  deterministic (probe precedes legacy inside one call; legacy never
  runs for migrated DLLs) — no `AddCommandCore2` change needed. But it
  forced the tests into production-mirroring shape: one DLL per
  spelling observation on the shared first-wins table (legacy File,
  gated System, probe hit/miss), RAII gate restore, absolute DLL paths
  (immune to earlier tests' directory changes).
- Proof: `ExeV1LinkTest` + 3 gate tests green; 234/234 across 20
  suites; `DBPCompiler` + `DarkEXE` targets exit 0 on the touched
  headers. The v1 chain is now proven from table registration to
  sealed thunk address; what remains deliberately undone is flipping
  the default and booting a real game (needs display/DX + lifecycle
  design).

## Execution record continued (slice 21: selective probe — no blind flip)

- The flip was NOT executed, on evidence: File's `READ BYTE`/`READ
  LONG`/`READ STRING` (by-ref, `kDbpFlagByRefOut`) and every `H`-array
  / `>4`-param command have no thunk lowering, so a token for them
  fails closed at boot. Blindly flipping the default would turn
  working file-reading games into boot errors. Stated plainly instead
  of done quietly.
- Instead the gate is now safe by construction: `TryLoadCommandsFromDescriptor`
  registers tokens ONLY for `IsThunkCompatible` commands; the legacy
  pass always runs after and fills every remaining spelling
  (identical-skip keeps first-registered tokens). No descriptor or
  script changes needed — compatibility is pure on existing data.
- Test design lesson, paid for twice: the shared table is first-wins,
  so any two-pass same-command observation collides with itself. All
  four gate tests now own a FRESH `CInstructionTable` (cold, exactly
  like production startup; ctor/dtor verified RAII-safe, lookup
  null-safe on empty) — hermetic, order- and filter-independent. The
  selective test is one production-order call asserting both spellings
  coexist: `READ BYTE` legacy, `CLOSE FILE` token.
- Proof: 4/4 gate tests green standalone and together; 235/235 across
  20 suites; `DBPCompiler` + `DarkEXE` exit 0. The default stays OFF
  until the golden campaign + lifecycle design are explicitly
  approved — but flipping it can no longer break unthunkable
  commands.