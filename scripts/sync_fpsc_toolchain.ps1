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
      - -Sync requires -UpdateManifest if pins would drift. It stages and verifies
        copies, backs up overwritten targets, rolls back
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

. (Join-Path $PSScriptRoot "DbpFilePublication.ps1")

# Build canonical source lookup (case-insensitive keys -> FileInfo).
$sourceExes = [System.Collections.Generic.Dictionary[string, System.IO.FileInfo]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
foreach ($exeName in @('DBPCompiler.exe', 'DarkEXE.exe', 'DBPDebugger.exe')) {
    $candidate = Join-Path $BuildBinDir $exeName
    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
        $sourceExes[$exeName] = Get-Item -LiteralPath $candidate
    }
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
$ManifestPath = (Get-Item -LiteralPath $ManifestPath).FullName
$rawBytes = [System.IO.File]::ReadAllBytes($ManifestPath)
$hasUtf8Bom = ($rawBytes.Length -ge 3 -and $rawBytes[0] -eq 0xEF -and $rawBytes[1] -eq 0xBB -and $rawBytes[2] -eq 0xBF)
$utf8Encoding = [System.Text.UTF8Encoding]::new($hasUtf8Bom, $true)
$manifestText = $utf8Encoding.GetString(
    $rawBytes,
    $(if ($hasUtf8Bom) { 3 } else { 0 }),
    $rawBytes.Length - $(if ($hasUtf8Bom) { 3 } else { 0 }))
$manifestObj = $manifestText | ConvertFrom-Json -ErrorAction Stop

$fpscCompilerDir = Join-Path $FpscRoot 'Dark Basic Pro Shared\Dark Basic Pro\Compiler'
$fpscProjectFilesDir = Join-Path $FpscRoot 'Dark Basic Pro Shared\Dark Basic Pro\Projects\FPSCREATOR\Files'
$fpscEditorFilesDir = Join-Path $FpscRoot 'FPS Creator Editor\Files'

# Compiler trees retain the package layout. Runtime mirrors flatten the DLLs
# into plugins. Only declared DLLs can create new entries in those directories.
$requiredPlugins = @{ plugins = @{}; 'plugins-licensed' = @{}; 'plugins-user' = @{} }
$runtimePlugins = @{}
$requiredExes = @('DBPCompiler.exe', 'DarkEXE.exe')
$artifacts = @{}
$darkExeLegacyRequired = $true
$manifestPins = New-Object System.Collections.Generic.List[object]
foreach ($entry in $manifestObj.artifacts) {
    $relative = $entry.path.Replace('\', '/')
    if ($entry.root -ne 'fpscCompiler' -or $relative -notmatch '\A(?:[a-z0-9_-]+/)?[a-z0-9_-][a-z0-9_. -]*\.[a-z0-9]+\z') {
        throw "Unsupported package artifact: $($entry.root)/$relative"
    }
    if ($artifacts.ContainsKey($entry.id)) { throw "Duplicate artifact id: $($entry.id)" }
    $artifacts[$entry.id] = $entry
    if (-not $entry.required) { continue }
    $source = $null
    if ($relative -match '^(plugins(?:-licensed|-user)?)/([^/]+\.dll)$') {
        $subdir = $Matches[1]
        $name = $Matches[2]
        if (-not $sourcePlugins.ContainsKey($name)) {
            throw "Required source binary missing: $(Join-Path $sourcePluginsDir $name)"
        }
        $source = $sourcePlugins[$name]
        $requiredPlugins[$subdir][$name] = $name
        $runtimePlugins[$name] = $name
    } elseif ($relative -in 'DBPCompiler.exe', 'DarkEXE.exe', 'DBPDebugger.exe') {
        if ($relative -notin $requiredExes) { $requiredExes += $relative }
        if (-not $sourceExes.ContainsKey($relative)) {
            throw "Required source binary missing: $(Join-Path $BuildBinDir $relative)"
        }
        $source = $sourceExes[$relative]
        if ($relative -eq 'DarkEXE.exe') {
            $darkExeLegacyRequired = $entry.provenanceClass -eq 'legacy-required'
            if ($darkExeLegacyRequired -and -not $IncludeLegacyDarkExe) { $source = $null }
        }
    }
    $destination = Join-Path $fpscCompilerDir $relative
    if (-not $source -and -not (Test-Path -LiteralPath $destination -PathType Leaf)) {
        throw "Required retained artifact missing: $destination"
    }
    if ($entry.PSObject.Properties['expectedSha256'] -or $entry.id -in 'dbp-compiler', 'dbpro-core') {
        if ($source) {
            $manifestPins.Add([pscustomobject]@{ Id = $entry.id; RelPath = $relative; Source = $source })
        } elseif ($entry.expectedSha256 -cne (Get-CachedSha256 $destination)) {
            throw "Retained artifact hash mismatch: $destination"
        }
    }
}
foreach ($id in 'dbp-compiler', 'dbpro-core') {
    $expectedPath = if ($id -eq 'dbp-compiler') { 'DBPCompiler.exe' } else { 'plugins/DBProCore.dll' }
    if (-not $artifacts.ContainsKey($id) -or -not $artifacts[$id].required -or
        $artifacts[$id].path.Replace('\', '/') -ne $expectedPath) {
        throw "Missing or invalid required artifact '$id' ($expectedPath)"
    }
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
        [hashtable]$PluginMap,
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
            if ($MandatoryRootExes -contains $exeName) {
                throw "Required source binary missing: $(Join-Path $BuildBinDir $exeName)"
            }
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
            if ($subdir -eq 'plugins' -or $PluginMap[$subdir].Count) {
                throw "Required plugin subdirectory not found ($Scope): $subPath"
            }
            continue
        }
        $missing = $PluginMap[$subdir].Clone()
        foreach ($file in (Get-ChildItem -LiteralPath $subPath -File -Filter '*.dll')) {
            if ($sourcePlugins.ContainsKey($file.Name)) {
                Add-Target -Scope $Scope -RelativePath "$subdir\$($file.Name)" -Source $sourcePlugins[$file.Name] -DestinationPath $file.FullName
                $missing.Remove($file.Name)
            }
        }
        foreach ($name in $missing.Values) {
            $source = $sourcePlugins[$name]
            $leaf = if ($Scope -eq 'fpsc-compiler') { $name } else { $source.Name }
            Add-Target -Scope $Scope -RelativePath "$subdir\$leaf" -Source $source -DestinationPath (Join-Path $subPath $leaf)
        }
    }
}

Add-DirectoryTargets -Scope 'install-compiler' -BaseDir $InstallCompilerDir `
    -RootExeNames @('DBPCompiler.exe', 'DarkEXE.exe', 'DBPDebugger.exe') `
    -MandatoryRootExes $requiredExes `
    -PluginSubdirs @('plugins', 'plugins-licensed', 'plugins-user') `
    -PluginMap $requiredPlugins

Add-DirectoryTargets -Scope 'fpsc-compiler' -BaseDir $fpscCompilerDir `
    -RootExeNames @('DBPCompiler.exe', 'DarkEXE.exe', 'DBPDebugger.exe') `
    -MandatoryRootExes $requiredExes `
    -PluginSubdirs @('plugins', 'plugins-licensed', 'plugins-user') `
    -PluginMap $requiredPlugins `
    -SkipLegacyDarkExe:($darkExeLegacyRequired -and -not $IncludeLegacyDarkExe)

Add-DirectoryTargets -Scope 'fpsc-project-files' -BaseDir $fpscProjectFilesDir `
    -IncludeRootCoreDll `
    -PluginSubdirs @('plugins') `
    -PluginMap @{ plugins = $runtimePlugins }

Add-DirectoryTargets -Scope 'fpsc-editor-files' -BaseDir $fpscEditorFilesDir `
    -IncludeRootCoreDll `
    -PluginSubdirs @('plugins') `
    -PluginMap @{ plugins = $runtimePlugins }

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
        if (-not (Test-Path -LiteralPath $target.DestinationPath -PathType Leaf)) {
            throw "Required retained artifact missing: $display"
        }
        $dstHash = Get-CachedSha256 $target.DestinationPath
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

if ($isSyncMode -and $UpdateManifest -and $updatedText -cne $manifestText) {
    # Commit the manifest last, under the same rollback boundary as the DLLs.
    $null = $updatedText | ConvertFrom-Json -ErrorAction Stop
    [byte[]]$manifestBytes = $utf8Encoding.GetPreamble() + $utf8Encoding.GetBytes($updatedText)
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $pendingCopies.Add([pscustomobject]@{
            Display = 'package manifest'
            Content = $manifestBytes
            DestinationPath = $ManifestPath
            SourcePath = $null
            SourceHash = [BitConverter]::ToString($sha.ComputeHash($manifestBytes)).Replace('-', '').ToLowerInvariant()
            OldHash = [BitConverter]::ToString($sha.ComputeHash($rawBytes)).Replace('-', '').ToLowerInvariant()
            Existed = $true
        })
    } finally {
        $sha.Dispose()
    }
}

if ($isSyncMode -and $pendingCopies.Count -gt 0) {
    if ($manifestEdits.Status -contains 'DRIFT') {
        throw 'Manifest pins would drift. Use -Sync -UpdateManifest to publish the new hashes.'
    }
    Publish-DbpFiles -PendingCopies $pendingCopies
    foreach ($op in $pendingCopies) {
        if ($op.SourcePath) {
            Write-Host ("[SYNCED]          {0}  {1} -> {2}" -f $op.Display, $op.OldHash, $op.SourceHash)
            $syncedCount++
        }
    }
}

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

Write-Host ("Summary: ok={0} synced={1} drift={2} missing={3} skippedLegacy={4} manifestDrift={5} manifestUpdated={6}" -f `
    $okCount, $syncedCount, $driftCount, $missingCount, $skippedLegacyCount, $manifestDriftCount, $manifestUpdatedCount)

if ($driftCount -gt 0 -or $missingCount -gt 0 -or $manifestDriftCount -gt 0) {
    exit 1
}
exit 0
