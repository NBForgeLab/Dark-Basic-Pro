<#
.SYNOPSIS
    Audits or synchronizes DarkBASIC Pro Release build outputs into
    Install\Compiler and the sibling FPS-Creator-Classic checkout.

.DESCRIPTION
    Single-source-of-truth drift check and sync tool:
      - Canonical sources are strictly <BuildBinDir>\{DBPCompiler.exe,DarkEXE.exe,DBPDebugger.exe}
        and <BuildBinDir>\plugins\*.dll. Stale copies in <BuildBinDir>\plugins-licensed\
        and <BuildBinDir>\plugins-user\ are never read.
      - Required target directories, plugins\ subdirectories, and the package
        manifest must exist; missing paths fail non-zero in both -Check and -Sync.
      - Existing filename casing in FPS-Creator-Classic (e.g. dbprosystemdebug.dll,
        convx.dll) is preserved verbatim on copy.
      - FPS-Creator-Classic\...\Compiler\DarkEXE.exe is treated as legacy-required
        (per fpsc-toolchain.package.json) and skipped unless -IncludeLegacyDarkExe
        is explicitly specified.
      - -Sync stages and verifies copies, backs up overwritten targets, rolls back
        every change if any copy or verification fails, and only writes
        fpsc-toolchain.package.json (-UpdateManifest) after all binary copies pass.
      - -UpdateManifest enforces lowercase 64-char hex expectedSha256 (matching
        package-spec.schema.json) while preserving exact JSON formatting, key
        ordering, encoding, and line endings.

.EXAMPLE
    .\scripts\sync_fpsc_toolchain.ps1 -Check

.EXAMPLE
    .\scripts\sync_fpsc_toolchain.ps1 -Sync -UpdateManifest
#>

[CmdletBinding(DefaultParameterSetName = 'Check')]
param(
    [Parameter(ParameterSetName = 'Check', Mandatory)]
    [switch]$Check,

    [Parameter(ParameterSetName = 'Sync', Mandatory)]
    [switch]$Sync,

    [Parameter(ParameterSetName = 'Sync')]
    [switch]$UpdateManifest,

    [switch]$IncludeLegacyDarkExe,

    [string]$BuildBinDir,
    [string]$InstallCompilerDir,
    [string]$FpscRoot,
    [string]$ManifestPath
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
if (-not $BuildBinDir) {
    $BuildBinDir = Join-Path $repoRoot 'out\build\windows-x64-release\bin\Release'
}
if (-not $InstallCompilerDir) {
    $InstallCompilerDir = Join-Path $repoRoot 'Install\Compiler'
}
if (-not $FpscRoot) {
    $FpscRoot = Join-Path (Split-Path $repoRoot -Parent) 'FPS-Creator-Classic'
}
if (-not $ManifestPath) {
    $ManifestPath = Join-Path $FpscRoot 'config\toolchain-package\fpsc-toolchain.package.json'
}

if (-not (Test-Path -LiteralPath $BuildBinDir -PathType Container)) {
    throw "Build output directory not found: $BuildBinDir"
}
$sourcePluginsDir = Join-Path $BuildBinDir 'plugins'
if (-not (Test-Path -LiteralPath $sourcePluginsDir -PathType Container)) {
    throw "Build plugins directory not found: $sourcePluginsDir"
}
if (-not (Test-Path -LiteralPath $ManifestPath -PathType Leaf)) {
    throw "Manifest not found: $ManifestPath"
}

$hashCache = @{}
function Get-CachedSha256 {
    param([Parameter(Mandatory)][string]$Path)
    if (-not $hashCache.ContainsKey($Path)) {
        $hashCache[$Path] = (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
    }
    return $hashCache[$Path]
}

function Get-UncachedSha256 {
    param([Parameter(Mandatory)][string]$Path)
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
}

# Build canonical source lookup (case-insensitive keys -> FileInfo).
$sourceExes = [System.Collections.Generic.Dictionary[string, System.IO.FileInfo]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
foreach ($exeName in @('DBPCompiler.exe', 'DarkEXE.exe', 'DBPDebugger.exe')) {
    $candidate = Join-Path $BuildBinDir $exeName
    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
        $sourceExes[$exeName] = Get-Item -LiteralPath $candidate
    }
}
if (-not $sourceExes.ContainsKey('DBPCompiler.exe')) {
    throw "Required source binary missing: $(Join-Path $BuildBinDir 'DBPCompiler.exe')"
}

# Fresh plugin DLLs always land in bin\Release\plugins (never plugins-licensed / plugins-user).
$sourcePlugins = [System.Collections.Generic.Dictionary[string, System.IO.FileInfo]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
foreach ($dll in (Get-ChildItem -LiteralPath $sourcePluginsDir -File -Filter '*.dll')) {
    $sourcePlugins[$dll.Name] = $dll
}
if (-not $sourcePlugins.ContainsKey('DBProCore.dll')) {
    throw "Required source binary missing: $(Join-Path $sourcePluginsDir 'DBProCore.dll')"
}

# Validate manifest JSON and determine whether FPSC Compiler\DarkEXE.exe is legacy-required.
$rawBytes = [System.IO.File]::ReadAllBytes($ManifestPath)
$hasUtf8Bom = ($rawBytes.Length -ge 3 -and $rawBytes[0] -eq 0xEF -and $rawBytes[1] -eq 0xBB -and $rawBytes[2] -eq 0xBF)
$utf8Encoding = [System.Text.UTF8Encoding]::new($hasUtf8Bom)
$manifestText = $utf8Encoding.GetString(
    $rawBytes,
    $(if ($hasUtf8Bom) { 3 } else { 0 }),
    $rawBytes.Length - $(if ($hasUtf8Bom) { 3 } else { 0 }))
$manifestObj = $manifestText | ConvertFrom-Json -ErrorAction Stop

$darkExeLegacyRequired = $true
$darkExeEntry = @($manifestObj.artifacts | Where-Object {
    $_.id -eq 'dark-exe' -or ($_.root -eq 'fpscCompiler' -and $_.path -eq 'DarkEXE.exe')
}) | Select-Object -First 1
if ($null -ne $darkExeEntry -and $darkExeEntry.provenanceClass -ne 'legacy-required') {
    $darkExeLegacyRequired = $false
}

$targets = New-Object System.Collections.Generic.List[object]

function Add-Target {
    param(
        [Parameter(Mandatory)][string]$Scope,
        [Parameter(Mandatory)][string]$RelativePath,
        [Parameter(Mandatory)][System.IO.FileInfo]$Source,
        [Parameter(Mandatory)][string]$DestinationPath,
        [switch]$SkipLegacy
    )
    $targets.Add([pscustomobject]@{
        Scope = $Scope
        RelativePath = $RelativePath
        SortKey = "$Scope\$RelativePath".ToLowerInvariant()
        Source = $Source
        DestinationPath = $DestinationPath
        SkipLegacy = [bool]$SkipLegacy
    })
}

function Add-DirectoryTargets {
    param(
        [Parameter(Mandatory)][string]$Scope,
        [Parameter(Mandatory)][string]$BaseDir,
        [string[]]$RootExeNames = @(),
        [string[]]$MandatoryRootExes = @(),
        [switch]$IncludeRootCoreDll,
        [string[]]$PluginSubdirs = @(),
        [string[]]$RequiredSubdirs = @('plugins'),
        [switch]$RequireCoreInPlugins,
        [switch]$SkipLegacyDarkExe
    )
    if (-not (Test-Path -LiteralPath $BaseDir -PathType Container)) {
        throw "Required target directory not found ($Scope): $BaseDir"
    }

    # Index existing files in BaseDir for exact casing preservation.
    $existingRoot = [System.Collections.Generic.Dictionary[string, System.IO.FileInfo]]::new(
        [System.StringComparer]::OrdinalIgnoreCase)
    foreach ($file in (Get-ChildItem -LiteralPath $BaseDir -File)) {
        $existingRoot[$file.Name] = $file
    }

    foreach ($exeName in $RootExeNames) {
        if (-not $sourceExes.ContainsKey($exeName)) {
            continue
        }
        $isMandatory = $MandatoryRootExes -contains $exeName
        $hasExisting = $existingRoot.ContainsKey($exeName)
        if (-not $hasExisting -and -not $isMandatory) {
            continue
        }
        $destFile = if ($hasExisting) { $existingRoot[$exeName].FullName } else { Join-Path $BaseDir $exeName }
        $relName = if ($hasExisting) { $existingRoot[$exeName].Name } else { $exeName }
        $skip = ($SkipLegacyDarkExe -and $exeName -ieq 'DarkEXE.exe')
        Add-Target -Scope $Scope -RelativePath $relName -Source $sourceExes[$exeName] -DestinationPath $destFile -SkipLegacy:$skip
    }

    if ($IncludeRootCoreDll) {
        $coreSource = $sourcePlugins['DBProCore.dll']
        $hasExisting = $existingRoot.ContainsKey('DBProCore.dll')
        $destFile = if ($hasExisting) { $existingRoot['DBProCore.dll'].FullName } else { Join-Path $BaseDir 'DBProCore.dll' }
        $relName = if ($hasExisting) { $existingRoot['DBProCore.dll'].Name } else { 'DBProCore.dll' }
        Add-Target -Scope $Scope -RelativePath $relName -Source $coreSource -DestinationPath $destFile
    }

    foreach ($subdir in $PluginSubdirs) {
        $subPath = Join-Path $BaseDir $subdir
        if (-not (Test-Path -LiteralPath $subPath -PathType Container)) {
            if ($RequiredSubdirs -contains $subdir) {
                throw "Required plugin subdirectory not found ($Scope): $subPath"
            }
            continue
        }
        $seenCore = $false
        foreach ($file in (Get-ChildItem -LiteralPath $subPath -File -Filter '*.dll')) {
            if ($sourcePlugins.ContainsKey($file.Name)) {
                Add-Target -Scope $Scope -RelativePath "$subdir\$($file.Name)" -Source $sourcePlugins[$file.Name] -DestinationPath $file.FullName
                if ($file.Name -ieq 'DBProCore.dll') {
                    $seenCore = $true
                }
            }
        }
        if ($RequireCoreInPlugins -and $subdir -ieq 'plugins' -and -not $seenCore) {
            Add-Target -Scope $Scope -RelativePath 'plugins\DBProCore.dll' -Source $sourcePlugins['DBProCore.dll'] -DestinationPath (Join-Path $subPath 'DBProCore.dll')
        }
    }
}

$fpscCompilerDir = Join-Path $FpscRoot 'Dark Basic Pro Shared\Dark Basic Pro\Compiler'
$fpscProjectFilesDir = Join-Path $FpscRoot 'Dark Basic Pro Shared\Dark Basic Pro\Projects\FPSCREATOR\Files'
$fpscEditorFilesDir = Join-Path $FpscRoot 'FPS Creator Editor\Files'

Add-DirectoryTargets -Scope 'install-compiler' -BaseDir $InstallCompilerDir `
    -RootExeNames @('DBPCompiler.exe', 'DarkEXE.exe', 'DBPDebugger.exe') `
    -MandatoryRootExes @('DBPCompiler.exe', 'DarkEXE.exe') `
    -PluginSubdirs @('plugins', 'plugins-licensed', 'plugins-user') `
    -RequiredSubdirs @('plugins') `
    -RequireCoreInPlugins

Add-DirectoryTargets -Scope 'fpsc-compiler' -BaseDir $fpscCompilerDir `
    -RootExeNames @('DBPCompiler.exe', 'DarkEXE.exe', 'DBPDebugger.exe') `
    -MandatoryRootExes @('DBPCompiler.exe', 'DarkEXE.exe') `
    -PluginSubdirs @('plugins', 'plugins-licensed', 'plugins-user') `
    -RequiredSubdirs @('plugins') `
    -RequireCoreInPlugins `
    -SkipLegacyDarkExe:($darkExeLegacyRequired -and -not $IncludeLegacyDarkExe)

Add-DirectoryTargets -Scope 'fpsc-project-files' -BaseDir $fpscProjectFilesDir `
    -IncludeRootCoreDll `
    -PluginSubdirs @('plugins') `
    -RequiredSubdirs @('plugins') `
    -RequireCoreInPlugins

Add-DirectoryTargets -Scope 'fpsc-editor-files' -BaseDir $fpscEditorFilesDir `
    -IncludeRootCoreDll `
    -PluginSubdirs @('plugins') `
    -RequiredSubdirs @('plugins') `
    -RequireCoreInPlugins

$okCount = 0
$syncedCount = 0
$driftCount = 0
$missingCount = 0
$skippedLegacyCount = 0
$manifestDriftCount = 0
$manifestUpdatedCount = 0

$isSyncMode = ($PSCmdlet.ParameterSetName -eq 'Sync')
$sortedTargets = @($targets | Sort-Object -Property SortKey)

# Prepare pending sync work so copies can be staged, verified, and rolled back atomically.
$pendingCopies = New-Object System.Collections.Generic.List[object]
foreach ($target in $sortedTargets) {
    $display = "$($target.Scope)\$($target.RelativePath)"
    if ($target.SkipLegacy) {
        $dstHash = if (Test-Path -LiteralPath $target.DestinationPath -PathType Leaf) {
            Get-CachedSha256 $target.DestinationPath
        } else {
            'MISSING'
        }
        Write-Host ("[SKIPPED-LEGACY]  {0}  dst={1}" -f $display, $dstHash)
        $skippedLegacyCount++
        continue
    }

    $srcHash = Get-CachedSha256 $target.Source.FullName
    if (-not (Test-Path -LiteralPath $target.DestinationPath -PathType Leaf)) {
        if ($isSyncMode) {
            $pendingCopies.Add([pscustomobject]@{
                Display = $display
                SourcePath = $target.Source.FullName
                DestinationPath = $target.DestinationPath
                SourceHash = $srcHash
                OldHash = 'MISSING'
                Existed = $false
            })
        } else {
            Write-Host ("[MISSING]         {0}  src={1}" -f $display, $srcHash)
            $missingCount++
        }
        continue
    }

    $dstHash = Get-CachedSha256 $target.DestinationPath
    if ($srcHash -eq $dstHash) {
        Write-Host ("[OK]              {0}  {1}" -f $display, $dstHash)
        $okCount++
        continue
    }

    if ($isSyncMode) {
        $pendingCopies.Add([pscustomobject]@{
            Display = $display
            SourcePath = $target.Source.FullName
            DestinationPath = $target.DestinationPath
            SourceHash = $srcHash
            OldHash = $dstHash
            Existed = $true
        })
    } else {
        Write-Host ("[DRIFT]           {0}  src={1}  dst={2}" -f $display, $srcHash, $dstHash)
        $driftCount++
    }
}

# Validate manifest pins before mutating anything.
$updatedText = $manifestText
$manifestEdits = New-Object System.Collections.Generic.List[object]
$manifestPins = @(
    [pscustomobject]@{ Id = 'dbp-compiler'; RelPath = 'DBPCompiler.exe'; Source = $sourceExes['DBPCompiler.exe'] }
    [pscustomobject]@{ Id = 'dbpro-core'; RelPath = 'plugins/DBProCore.dll'; Source = $sourcePlugins['DBProCore.dll'] }
)
foreach ($pin in $manifestPins) {
    $srcHash = Get-CachedSha256 $pin.Source.FullName
    $escapedId = [regex]::Escape($pin.Id)
    $blockPattern = "\{[^{}]*""id""\s*:\s*""$escapedId""[^{}]*\}"
    $blockMatch = [regex]::Match($updatedText, $blockPattern)
    if (-not $blockMatch.Success) {
        throw "Artifact entry '$($pin.Id)' not found in manifest $ManifestPath"
    }
    $blockText = $blockMatch.Value
    $anyHashMatch = [regex]::Match($blockText, '("expectedSha256"\s*:\s*")([^"]*)(")')
    if (-not $anyHashMatch.Success) {
        throw "Artifact entry '$($pin.Id)' has no expectedSha256 field in manifest $ManifestPath"
    }
    $rawHash = $anyHashMatch.Groups[2].Value
    # Enforce package-spec.schema.json: ^[0-9a-f]{64}$ (strict lowercase hex).
    if (-not [regex]::IsMatch($rawHash, '^[0-9a-f]{64}$')) {
        throw "Artifact entry '$($pin.Id)' expectedSha256 must be lowercase 64-char hex (found '$rawHash')"
    }
    if ($rawHash -ceq $srcHash) {
        $manifestEdits.Add([pscustomobject]@{ Pin = $pin; Status = 'OK'; OldHash = $rawHash; NewHash = $srcHash })
    } elseif ($isSyncMode -and $UpdateManifest) {
        $newBlock = $blockText.Substring(0, $anyHashMatch.Groups[2].Index) +
            $srcHash +
            $blockText.Substring($anyHashMatch.Groups[2].Index + $anyHashMatch.Groups[2].Length)
        $updatedText = $updatedText.Substring(0, $blockMatch.Index) +
            $newBlock +
            $updatedText.Substring($blockMatch.Index + $blockMatch.Length)
        $manifestEdits.Add([pscustomobject]@{ Pin = $pin; Status = 'UPDATE'; OldHash = $rawHash; NewHash = $srcHash })
    } else {
        $manifestEdits.Add([pscustomobject]@{ Pin = $pin; Status = 'DRIFT'; OldHash = $rawHash; NewHash = $srcHash })
    }
}

if ($isSyncMode -and $pendingCopies.Count -gt 0) {
    $backupRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("dbp-sync-bak-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $backupRoot -Force | Out-Null
    $applied = New-Object System.Collections.Generic.List[object]
    try {
        # Back up and stage verified copies before overwriting any live target.
        $idx = 0
        foreach ($op in $pendingCopies) {
            $dstDir = Split-Path -Parent $op.DestinationPath
            if (-not (Test-Path -LiteralPath $dstDir)) {
                New-Item -ItemType Directory -Path $dstDir -Force | Out-Null
            }
            $backupPath = $null
            if ($op.Existed) {
                $backupPath = Join-Path $backupRoot ("bak-{0}.bin" -f $idx)
                [System.IO.File]::Copy($op.DestinationPath, $backupPath, $true)
            }
            $stagePath = Join-Path $dstDir (".dbp-sync-{0}-{1}.tmp" -f [guid]::NewGuid().ToString("N"), $idx)
            [System.IO.File]::Copy($op.SourcePath, $stagePath, $true)
            $stageHash = Get-UncachedSha256 $stagePath
            if ($stageHash -ne $op.SourceHash) {
                Remove-Item -LiteralPath $stagePath -Force -ErrorAction SilentlyContinue
                throw "Staged hash mismatch for $($op.Display) ($stageHash != $($op.SourceHash))"
            }
            $op | Add-Member -NotePropertyName BackupPath -NotePropertyValue $backupPath -Force
            $op | Add-Member -NotePropertyName StagePath -NotePropertyValue $stagePath -Force
            $idx++
        }

        # Apply staged copies while preserving exact existing NTFS filename casing.
        foreach ($op in $pendingCopies) {
            $applied.Add($op)
            [System.IO.File]::Copy($op.StagePath, $op.DestinationPath, $true)
            $verifyHash = Get-UncachedSha256 $op.DestinationPath
            if ($verifyHash -ne $op.SourceHash) {
                throw "Hash verification failed after copying $($op.Display) ($verifyHash != $($op.SourceHash))"
            }
            $hashCache[$op.DestinationPath] = $verifyHash
            Write-Host ("[SYNCED]          {0}  {1} -> {2}" -f $op.Display, $op.OldHash, $verifyHash)
            $syncedCount++
        }
    }
    catch {
        $syncError = $_
        # Roll back every target touched in this transaction in reverse order.
        for ($r = $applied.Count - 1; $r -ge 0; $r--) {
            $op = $applied[$r]
            try {
                if ($op.Existed -and $op.BackupPath -and (Test-Path -LiteralPath $op.BackupPath -PathType Leaf)) {
                    [System.IO.File]::Copy($op.BackupPath, $op.DestinationPath, $true)
                } elseif (-not $op.Existed -and (Test-Path -LiteralPath $op.DestinationPath -PathType Leaf)) {
                    Remove-Item -LiteralPath $op.DestinationPath -Force -ErrorAction SilentlyContinue
                }
            }
            catch {
                Write-Warning "Rollback failed for $($op.Display): $_"
            }
        }
        throw $syncError
    }
    finally {
        foreach ($op in $pendingCopies) {
            if (($op.PSObject.Properties.Name -contains 'StagePath') -and $op.StagePath -and
                (Test-Path -LiteralPath $op.StagePath -PathType Leaf)) {
                Remove-Item -LiteralPath $op.StagePath -Force -ErrorAction SilentlyContinue
            }
        }
        if (Test-Path -LiteralPath $backupRoot) {
            Remove-Item -LiteralPath $backupRoot -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

# Report / atomically commit manifest updates ONLY after all binary copies succeed.
foreach ($edit in $manifestEdits) {
    switch ($edit.Status) {
        'OK' {
            Write-Host ("[MANIFEST-OK]     {0} ({1})  {2}" -f $edit.Pin.Id, $edit.Pin.RelPath, $edit.OldHash)
            $okCount++
        }
        'UPDATE' {
            Write-Host ("[MANIFEST-UPDATE] {0} ({1})  {2} -> {3}" -f $edit.Pin.Id, $edit.Pin.RelPath, $edit.OldHash, $edit.NewHash)
            $manifestUpdatedCount++
        }
        'DRIFT' {
            Write-Host ("[MANIFEST-DRIFT]  {0} ({1})  src={2}  manifest={3}" -f $edit.Pin.Id, $edit.Pin.RelPath, $edit.NewHash, $edit.OldHash)
            $manifestDriftCount++
        }
    }
}

if ($manifestUpdatedCount -gt 0) {
    # Validate JSON integrity before writing back atomically.
    $null = $updatedText | ConvertFrom-Json -ErrorAction Stop
    $manifestDir = Split-Path -Parent ([System.IO.Path]::GetFullPath($ManifestPath))
    $manifestTmp = Join-Path $manifestDir (".manifest-{0}.tmp" -f [guid]::NewGuid().ToString("N"))
    try {
        [System.IO.File]::WriteAllText($manifestTmp, $updatedText, $utf8Encoding)
        [System.IO.File]::Copy($manifestTmp, $ManifestPath, $true)
    }
    finally {
        if (Test-Path -LiteralPath $manifestTmp -PathType Leaf) {
            Remove-Item -LiteralPath $manifestTmp -Force -ErrorAction SilentlyContinue
        }
    }
}

Write-Host ("Summary: ok={0} synced={1} drift={2} missing={3} skippedLegacy={4} manifestDrift={5} manifestUpdated={6}" -f `
    $okCount, $syncedCount, $driftCount, $missingCount, $skippedLegacyCount, $manifestDriftCount, $manifestUpdatedCount)

if (-not $isSyncMode -and ($driftCount -gt 0 -or $missingCount -gt 0 -or $manifestDriftCount -gt 0)) {
    exit 1
}
exit 0
