<#
.SYNOPSIS
    Audits FPSC buildfiles.ini and/or launches a built game executable under
    tools/smoke/smoke_probe.cpp to verify clean MemoryPE loading and XAudio2
    audio dependencies.

.DESCRIPTION
    Replaces ad-hoc scratch smoke scripts with parameterized, deterministic
    checks:
      1. buildfiles.ini audit: line count, exact same-stem .dds/.tga collisions,
         duplicate entries, forbidden audio references (default: squeak\leap.wav),
         and first audio entry.
      2. Live launch audit: compiles smoke_probe.cpp (unless -ProbeExe is given),
         runs the target executable under Win32 debug events, and validates
         MEMPE_UNIQUE, DUPS=0, XAUDIO2=1, DSOUND=0, FAULTS=0, and clean exit code.

.EXAMPLE
    .\tools\smoke\verify_fpsc_smoke.ps1 -BuildFilesIni path\to\buildfiles.ini

.EXAMPLE
    .\tools\smoke\verify_fpsc_smoke.ps1 -BuildFilesIni path\to\buildfiles.ini -GameExe path\to\SmokeGame.exe -RequireXAudio2
#>

[CmdletBinding()]
param(
    [string]$BuildFilesIni,
    [string]$GameExe,
    [string]$GameArgs = "",
    [string]$WorkingDirectory,
    [ValidateRange(1, 600000)]
    [int]$TimeoutMs = 6000,
    [string[]]$ForbiddenAudio = @('squeak\leap.wav'),
    [switch]$RequireXAudio2,
    [switch]$AllowNoMempe,
    [switch]$AllowDsound,
    [switch]$PrintModules,
    [string]$ProbeExe,
    [switch]$KeepProbe,
    [string]$JsonOutputPath
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $BuildFilesIni -and -not $GameExe) {
    throw "Specify at least one of -BuildFilesIni or -GameExe."
}

function Invoke-BuildFilesAudit {
    param(
        [Parameter(Mandatory)][string]$IniPath,
        [string[]]$ForbiddenPatterns
    )
    if (-not (Test-Path -LiteralPath $IniPath)) {
        throw "buildfiles.ini not found: $IniPath"
    }

    $lines = @(Get-Content -LiteralPath $IniPath | Where-Object { $_.Trim().Length -gt 0 })
    $seenExact = @{}
    $duplicates = New-Object System.Collections.Generic.List[string]
    $ddsStems = @{}
    $tgaStems = @{}
    $forbiddenHits = New-Object System.Collections.Generic.List[string]
    $firstSound = ""

    foreach ($rawLine in $lines) {
        $entry = $rawLine.Trim().Replace('/', '\')
        $entry = $entry -replace '\\{2,}', '\'
        while ($entry.StartsWith('.\')) {
            $entry = $entry.Substring(2)
        }
        $lower = $entry.ToLowerInvariant()

        if ($seenExact.ContainsKey($lower)) {
            $duplicates.Add($entry)
        } else {
            $seenExact[$lower] = $true
        }

        $ext = [System.IO.Path]::GetExtension($lower)
        $stem = $lower.Substring(0, $lower.Length - $ext.Length)
        if ($ext -eq '.dds') {
            $ddsStems[$stem] = $entry
        } elseif ($ext -eq '.tga') {
            $tgaStems[$stem] = $entry
        }

        if (-not $firstSound -and ($ext -in '.wav', '.ogg', '.mp3')) {
            $firstSound = $entry
        }

        foreach ($pattern in $ForbiddenPatterns) {
            if (-not $pattern) { continue }
            $normPattern = $pattern.Replace('/', '\').ToLowerInvariant()
            if ($lower.Contains($normPattern)) {
                $forbiddenHits.Add($entry)
            }
        }
    }

    $collisions = New-Object System.Collections.Generic.List[string]
    foreach ($stem in ($ddsStems.Keys | Sort-Object)) {
        if ($tgaStems.ContainsKey($stem)) {
            $collisions.Add("$($ddsStems[$stem]) <-> $($tgaStems[$stem])")
        }
    }

    $passed = ($collisions.Count -eq 0) -and ($forbiddenHits.Count -eq 0) -and ($duplicates.Count -eq 0)
    Write-Host ("BF_LINES={0} DUPLICATES={1} TGA_DDS_COLLISIONS={2} FORBIDDEN_AUDIO={3} FIRST_SOUND={4}" -f `
        $lines.Count, $duplicates.Count, $collisions.Count, $forbiddenHits.Count, $firstSound)
    foreach ($c in $collisions) {
        Write-Host "  COLLISION: $c"
    }
    foreach ($d in $duplicates) {
        Write-Host "  DUPLICATE: $d"
    }
    foreach ($f in $forbiddenHits) {
        Write-Host "  FORBIDDEN_AUDIO: $f"
    }

    return [pscustomobject][ordered]@{
        path = (Resolve-Path -LiteralPath $IniPath).Path
        lines = $lines.Count
        duplicates = $duplicates.ToArray()
        tgaDdsCollisions = $collisions.ToArray()
        forbiddenAudioHits = $forbiddenHits.ToArray()
        firstSound = $firstSound
        passed = $passed
    }
}

function Find-MsvcVcvars64 {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) {
        throw "vswhere.exe not found; pass -ProbeExe with a prebuilt smoke_probe.exe."
    }
    $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
    if ($LASTEXITCODE -ne 0 -or -not $installPath) {
        throw "Visual Studio C++ x64 toolset not found; pass -ProbeExe with a prebuilt smoke_probe.exe."
    }
    $vcvars = Join-Path ($installPath | Select-Object -First 1) "VC\Auxiliary\Build\vcvars64.bat"
    if (-not (Test-Path -LiteralPath $vcvars)) {
        throw "vcvars64.bat not found at $vcvars"
    }
    return $vcvars
}

function Build-SmokeProbe {
    param([Parameter(Mandatory)][string]$OutDir)
    $source = Join-Path $PSScriptRoot "smoke_probe.cpp"
    if (-not (Test-Path -LiteralPath $source)) {
        throw "smoke_probe.cpp not found at $source"
    }
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
    $exeOut = Join-Path $OutDir "smoke_probe.exe"
    $objOut = Join-Path $OutDir "smoke_probe.obj"
    $vcvars = Find-MsvcVcvars64

    $batPath = Join-Path $OutDir "build_smoke_probe.cmd"
    $batContent = @(
        '@echo off'
        "call `"$vcvars`" >nul || exit /b 1"
        "cl /nologo /std:c++17 /O2 /W4 /WX /permissive- /EHsc /Fo:`"$objOut`" /Fe:`"$exeOut`" `"$source`" /link psapi.lib || exit /b 1"
    ) -join "`r`n"
    [System.IO.File]::WriteAllText($batPath, $batContent + "`r`n", [System.Text.Encoding]::ASCII)
    $buildOutput = & cmd.exe /d /c $batPath 2>&1
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $exeOut)) {
        throw "Failed to compile smoke_probe.cpp:`n$($buildOutput | Out-String)"
    }
    return $exeOut
}

$overallPass = $true
$report = [ordered]@{}
$tempProbeDir = $null

try {
    if ($BuildFilesIni) {
        $bfResult = Invoke-BuildFilesAudit -IniPath $BuildFilesIni -ForbiddenPatterns $ForbiddenAudio
        $report.buildFiles = $bfResult
        if (-not $bfResult.passed) {
            $overallPass = $false
        }
    }

    if ($GameExe) {
        if (-not (Test-Path -LiteralPath $GameExe)) {
            throw "Game executable not found: $GameExe"
        }
        $resolvedExe = (Resolve-Path -LiteralPath $GameExe).Path
        $resolvedCwd = if ($WorkingDirectory) {
            (Resolve-Path -LiteralPath $WorkingDirectory).Path
        } else {
            Split-Path -Parent $resolvedExe
        }

        if ($ProbeExe) {
            if (-not (Test-Path -LiteralPath $ProbeExe)) {
                throw "Probe executable not found: $ProbeExe"
            }
            $probePath = (Resolve-Path -LiteralPath $ProbeExe).Path
        } else {
            $tempProbeDir = Join-Path ([System.IO.Path]::GetTempPath()) ("dbp-smoke-probe-" + [guid]::NewGuid().ToString("N"))
            $probePath = Build-SmokeProbe -OutDir $tempProbeDir
            if ($KeepProbe) {
                Write-Host "KEEP_PROBE_DIR=$tempProbeDir"
                Write-Host "KEEP_PROBE_EXE=$probePath"
            }
        }

        $probeArgs = @(
            '--exe', $resolvedExe,
            '--cwd', $resolvedCwd,
            '--timeout-ms', $TimeoutMs.ToString()
        )
        if ($GameArgs) {
            $probeArgs += @('--args', $GameArgs)
        }
        if ($RequireXAudio2) {
            $probeArgs += '--require-xaudio2'
        }
        if ($AllowNoMempe) {
            $probeArgs += '--allow-no-mempe'
        }
        if ($AllowDsound) {
            $probeArgs += '--allow-dsound'
        }
        if ($PrintModules) {
            $probeArgs += '--print-modules'
        }

        $probeOutput = @(& $probePath @probeArgs 2>&1)
        $probeExit = $LASTEXITCODE
        foreach ($line in $probeOutput) {
            Write-Host $line
        }

        $summaryLine = ($probeOutput | Where-Object { $_ -match '^MEMPE_UNIQUE=' } | Select-Object -Last 1)
        $metrics = $null
        if ($summaryLine -match 'MEMPE_UNIQUE=(\d+) DUPS=(\d+) XAUDIO2=(\d+) DSOUND=(\d+) FAULTS=(\d+) FIRST_CHANCE_FAULTS=(\d+) EXITED=(\d+) EXITCODE=(\d+)') {
            $metrics = [pscustomobject][ordered]@{
                mempeUnique = [int]$Matches[1]
                dups = [int]$Matches[2]
                xaudio2 = [int]$Matches[3]
                dsound = [int]$Matches[4]
                faults = [int]$Matches[5]
                firstChanceFaults = [int]$Matches[6]
                exited = [int]$Matches[7]
                exitCode = [int]$Matches[8]
            }
        }

        $launchPassed = ($probeExit -eq 0) -and ($null -ne $metrics)
        $report.launch = [pscustomobject][ordered]@{
            gameExe = $resolvedExe
            workingDirectory = $resolvedCwd
            args = $GameArgs
            probeExitCode = $probeExit
            metrics = $metrics
            passed = $launchPassed
        }
        if (-not $launchPassed) {
            $overallPass = $false
        }
    }

    $report.passed = $overallPass
    if ($JsonOutputPath) {
        $jsonDir = Split-Path -Parent ([System.IO.Path]::GetFullPath($JsonOutputPath))
        if ($jsonDir -and -not (Test-Path -LiteralPath $jsonDir)) {
            New-Item -ItemType Directory -Path $jsonDir -Force | Out-Null
        }
        ($report | ConvertTo-Json -Depth 6) | Set-Content -LiteralPath $JsonOutputPath -Encoding utf8
    }

    if (-not $overallPass) {
        exit 1
    }
    exit 0
}
finally {
    if ($tempProbeDir -and -not $KeepProbe -and (Test-Path -LiteralPath $tempProbeDir)) {
        Remove-Item -LiteralPath $tempProbeDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
