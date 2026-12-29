# FPSC Smoke Verification Tooling

Standalone, parameterized smoke checks promoted from the ad-hoc `check_mempe_dups`, `buildfiles.ini` audit, and `SmokeGame.exe` launch probes. No hardcoded workspace or conversation paths are used.

## Files

- `smoke_probe.cpp`: Win32 debug-event harness that launches a target executable (`CreateProcessW` with `DEBUG_ONLY_THIS_PROCESS`), parses ANSI and UTF-16 `[MemoryPE] Loaded module '<name>'` output strings, tracks `xaudio2` / `dsound.dll` OS DLL loads, records access violations (`0xC0000005`), ensures clean child termination, and prints:

  ```text
  MEMPE_UNIQUE=<n> DUPS=<n> XAUDIO2=<0|1> DSOUND=<0|1> FAULTS=<n> FIRST_CHANCE_FAULTS=<n> EXITED=<0|1> EXITCODE=<n>
  ```

- `verify_fpsc_smoke.ps1`: PowerShell orchestrator supporting:
  - `buildfiles.ini` audits: line count (`BF_LINES`), duplicate entries (`DUPLICATES`), case-insensitive same-path `.dds`/`.tga` collisions (`TGA_DDS_COLLISIONS`), forbidden audio entries (default `squeak\leap.wav`), and `FIRST_SOUND`.
  - Live launch audits: compiles `smoke_probe.cpp` on demand into a temporary directory via `vswhere` + `vcvars64.bat` (or runs a prebuilt `-ProbeExe`), forwards launch options, and optionally writes a JSON summary via `-JsonOutputPath`.

## Build `smoke_probe.exe` Manually

From a Visual Studio 2026 x64 Developer Command Prompt:

```cmd
cl /nologo /std:c++17 /O2 /W4 /permissive- /EHsc tools\smoke\smoke_probe.cpp /link psapi.lib
```

## Usage Examples

Audit `buildfiles.ini` only:

```pwsh
.\tools\smoke\verify_fpsc_smoke.ps1 -BuildFilesIni "C:\path\to\buildfiles.ini"
```

Audit `buildfiles.ini` and launch a built `SmokeGame.exe` (requiring `XAudio2`, zero `dsound.dll`, zero MemoryPE duplicates, zero unhandled faults):

```pwsh
.\tools\smoke\verify_fpsc_smoke.ps1 `
    -BuildFilesIni "C:\path\to\buildfiles.ini" `
    -GameExe "C:\path\to\SmokeGame\SmokeGame.exe" `
    -RequireXAudio2
```

Launch `FPSC-Game.exe -t` directly with a prebuilt probe:

```pwsh
.\tools\smoke\verify_fpsc_smoke.ps1 `
    -GameExe "C:\path\to\Projects\FPSCREATOR\FPSC-Game.exe" `
    -GameArgs "-t" `
    -ProbeExe "C:\path\to\smoke_probe.exe" `
    -PrintModules
```

## Exit Codes

- `0`: All requested audits passed (`DUPS=0`, `DSOUND=0` unless `-AllowDsound`, `XAUDIO2=1` if `-RequireXAudio2`, `MEMPE_UNIQUE>0` unless `-AllowNoMempe`, `FAULTS=0`, clean exit code, `TGA_DDS_COLLISIONS=0`, `DUPLICATES=0`, `FORBIDDEN_AUDIO=0`).
- `1`: One or more verification assertions failed.
- `2`: `smoke_probe.exe` argument or process-launch error.
