Describe "FPSC toolchain sync and drift audit" -Tag 'deploy', 'toolchain' {
    BeforeAll {
        # Pester v6 separates discovery from run per file, so helpers live on
        # script scope established at run time.
        $script:SyncScript = Join-Path (Resolve-Path -LiteralPath (
            Join-Path $PSScriptRoot "..\..")).Path "scripts\sync_fpsc_toolchain.ps1"

        function script:Get-HexSha256([string]$Path) {
            return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
        }

        function script:Get-FixtureSnapshot([string]$Root) {
            Get-ChildItem -LiteralPath $Root -File -Recurse -Force | Sort-Object FullName | ForEach-Object {
                "$($_.FullName) $(script:Get-HexSha256 $_.FullName)"
            }
        }

        function script:Write-Bytes([string]$Path, [string]$Text) {
            $dir = Split-Path -Parent $Path
            if (-not (Test-Path -LiteralPath $dir)) {
                New-Item -ItemType Directory -Path $dir -Force | Out-Null
            }
            [System.IO.File]::WriteAllBytes($Path, [System.Text.Encoding]::ASCII.GetBytes($Text))
        }

        function script:New-ToolchainFixture([switch]$Aligned) {
            $root = Join-Path ([System.IO.Path]::GetTempPath()) (
                "dbpsync-" + [guid]::NewGuid().ToString("N"))

            $buildBin = Join-Path $root "dbp\out\build\windows-x64-release\bin\Release"
            $installDir = Join-Path $root "dbp\Install\Compiler"
            $fpscRoot = Join-Path $root "fpsc"
            $fpscCompiler = Join-Path $fpscRoot "Dark Basic Pro Shared\Dark Basic Pro\Compiler"
            $fpscProjectFiles = Join-Path $fpscRoot "Dark Basic Pro Shared\Dark Basic Pro\Projects\FPSCREATOR\Files"
            $fpscEditorFiles = Join-Path $fpscRoot "FPS Creator Editor\Files"
            $manifestPath = Join-Path $fpscRoot "config\toolchain-package\fpsc-toolchain.package.json"

            $vSrc = "v2"
            $vDst = if ($Aligned) { "v2" } else { "v1" }

            # Build source (canonical fresh outputs live in bin\Release and bin\Release\plugins).
            script:Write-Bytes (Join-Path $buildBin "DBPCompiler.exe") "compiler-$vSrc"
            script:Write-Bytes (Join-Path $buildBin "DarkEXE.exe") "darkexe-$vSrc"
            script:Write-Bytes (Join-Path $buildBin "plugins\DBProCore.dll") "core-$vSrc"
            script:Write-Bytes (Join-Path $buildBin "plugins\DBProSystemDebug.dll") "system-$vSrc"
            script:Write-Bytes (Join-Path $buildBin "plugins\LightMapper.dll") "lightmapper-$vSrc"
            script:Write-Bytes (Join-Path $buildBin "plugins\DBProODEDebug.dll") "ode-$vSrc"
            # Stale copies in build plugins-licensed / plugins-user must NEVER be used.
            script:Write-Bytes (Join-Path $buildBin "plugins-licensed\LightMapper.dll") "STALE-BUILD-LM"
            script:Write-Bytes (Join-Path $buildBin "plugins-user\DBProODEDebug.dll") "STALE-BUILD-ODE"

            # DBP Install\Compiler.
            script:Write-Bytes (Join-Path $installDir "DBPCompiler.exe") "compiler-$vDst"
            script:Write-Bytes (Join-Path $installDir "DarkEXE.exe") "darkexe-$vDst"
            script:Write-Bytes (Join-Path $installDir "plugins\DBProCore.dll") "core-$vDst"
            script:Write-Bytes (Join-Path $installDir "plugins\DBProSystemDebug.dll") "system-$vDst"
            script:Write-Bytes (Join-Path $installDir "plugins\LightMapper.dll") "lightmapper-$vDst"
            script:Write-Bytes (Join-Path $installDir "plugins-licensed\LightMapper.dll") "lightmapper-$vDst"
            script:Write-Bytes (Join-Path $installDir "plugins-user\DBProODEDebug.dll") "ode-$vDst"

            # FPSC Compiler (note legacy-required DarkEXE.exe and lowercase dbprosystemdebug.dll).
            script:Write-Bytes (Join-Path $fpscCompiler "DBPCompiler.exe") "compiler-$vDst"
            script:Write-Bytes (Join-Path $fpscCompiler "DarkEXE.exe") "darkexe-legacy-retained"
            script:Write-Bytes (Join-Path $fpscCompiler "plugins\DBProCore.dll") "core-$vDst"
            script:Write-Bytes (Join-Path $fpscCompiler "plugins\dbprosystemdebug.dll") "system-$vDst"
            script:Write-Bytes (Join-Path $fpscCompiler "plugins\LightMapper.dll") "lightmapper-$vDst"
            script:Write-Bytes (Join-Path $fpscCompiler "plugins-licensed\LightMapper.dll") "lightmapper-$vDst"
            script:Write-Bytes (Join-Path $fpscCompiler "plugins-user\DBProODEDebug.dll") "ode-$vDst"

            # FPSC Projects\FPSCREATOR\Files and FPS Creator Editor\Files.
            foreach ($filesDir in @($fpscProjectFiles, $fpscEditorFiles)) {
                script:Write-Bytes (Join-Path $filesDir "DBProCore.dll") "core-$vDst"
                script:Write-Bytes (Join-Path $filesDir "plugins\DBProCore.dll") "core-$vDst"
                script:Write-Bytes (Join-Path $filesDir "plugins\dbprosystemdebug.dll") "system-$vDst"
                script:Write-Bytes (Join-Path $filesDir "plugins\LightMapper.dll") "lightmapper-$vDst"
            }

            $compilerHash = script:Get-HexSha256 (Join-Path $installDir "DBPCompiler.exe")
            $coreHash = script:Get-HexSha256 (Join-Path $installDir "plugins\DBProCore.dll")

            $manifestTemplate = @(
                '{'
                '  "$schema": "./package-spec.schema.json",'
                '  "formatVersion": 1,'
                '  "packageId": "fps-creator-classic-darkbasic-toolchain",'
                '  "artifacts": ['
                '    {'
                '      "id": "dbp-compiler",'
                '      "root": "fpscCompiler",'
                '      "path": "DBPCompiler.exe",'
                '      "role": "compiler",'
                '      "required": true,'
                '      "architecture": "x64",'
                '      "provenanceClass": "approved-modern",'
                "      `"expectedSha256`": `"$compilerHash`""
                '    },'
                '    {'
                '      "id": "dark-exe",'
                '      "root": "fpscCompiler",'
                '      "path": "DarkEXE.exe",'
                '      "role": "support",'
                '      "required": true,'
                '      "architecture": "x64",'
                '      "provenanceClass": "legacy-required"'
                '    },'
                '    {'
                '      "id": "dbpro-core",'
                '      "root": "fpscCompiler",'
                '      "path": "plugins/DBProCore.dll",'
                '      "role": "core-runtime",'
                '      "required": true,'
                '      "architecture": "x64",'
                '      "provenanceClass": "approved-modern",'
                "      `"expectedSha256`": `"$coreHash`""
                '    },'
                '    {'
                '      "id": "dbpro-system",'
                '      "root": "fpscCompiler",'
                '      "path": "plugins/dbprosystemdebug.dll",'
                '      "role": "official-plugin",'
                '      "required": true,'
                '      "architecture": "x64",'
                '      "provenanceClass": "fpsc-transition"'
                '    }'
                '  ]'
                '}'
            ) -join "`r`n"
            $manifestTemplate += "`r`n"
            script:Write-Bytes $manifestPath $manifestTemplate

            return [pscustomobject]@{
                Root = $root
                BuildBinDir = $buildBin
                InstallCompilerDir = $installDir
                FpscRoot = $fpscRoot
                FpscCompilerDir = $fpscCompiler
                FpscProjectFilesDir = $fpscProjectFiles
                FpscEditorFilesDir = $fpscEditorFiles
                ManifestPath = $manifestPath
                OriginalManifest = $manifestTemplate
                OldCompilerHash = $compilerHash
                OldCoreHash = $coreHash
            }
        }

        function script:Invoke-SyncTool {
            param(
                [Parameter(Mandatory)]$Fixture,
                [string[]]$ExtraArgs
            )
            $cmdArgs = @(
                '-NoProfile', '-ExecutionPolicy', 'Bypass',
                '-File', $script:SyncScript,
                '-BuildBinDir', $Fixture.BuildBinDir,
                '-InstallCompilerDir', $Fixture.InstallCompilerDir,
                '-FpscRoot', $Fixture.FpscRoot,
                '-ManifestPath', $Fixture.ManifestPath
            ) + $ExtraArgs
            $output = & pwsh @cmdArgs 2>&1
            return [pscustomobject]@{
                ExitCode = $LASTEXITCODE
                Output = ($output | Out-String)
            }
        }
    }

    It "Rejects missing mandatory <Relative> under <Scope>" -ForEach @(
        @{ Scope = 'BuildBinDir'; Relative = 'DarkEXE.exe' }
        @{ Scope = 'BuildBinDir'; Relative = 'plugins\DBProSystemDebug.dll' }
        @{ Scope = 'FpscCompilerDir'; Relative = 'DarkEXE.exe' }
        @{ Scope = 'FpscCompilerDir'; Relative = 'plugins\dbprosystemdebug.dll' }
        @{ Scope = 'FpscEditorFilesDir'; Relative = 'plugins\dbprosystemdebug.dll' }
        @{ Scope = 'FpscProjectFilesDir'; Relative = 'plugins\dbprosystemdebug.dll' }
        @{ Scope = 'InstallCompilerDir'; Relative = 'plugins\DBProSystemDebug.dll' }
    ) {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $target = Join-Path $fx.$Scope $Relative
            Remove-Item -LiteralPath $target
            $result = script:Invoke-SyncTool $fx @('-Check')
            $result.ExitCode | Should -Not -Be 0
            $result.Output | Should -Match ([regex]::Escape((Split-Path $target -Leaf)))
            $sync = script:Invoke-SyncTool $fx @('-Sync', '-UpdateManifest')
            if ($Scope -eq 'BuildBinDir' -or $Relative -eq 'DarkEXE.exe') {
                $sync.ExitCode | Should -Not -Be 0
            } else {
                $sync.ExitCode | Should -Be 0 -Because $sync.Output
                [IO.File]::ReadAllText($target) | Should -Be 'system-v2'
            }
        } finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force
        }
    }

    It "Refuses to publish binaries when pins would drift without -UpdateManifest" {
        $fx = script:New-ToolchainFixture
        try {
            $before = script:Get-FixtureSnapshot $fx.Root
            $result = script:Invoke-SyncTool $fx @('-Sync')
            $result.ExitCode | Should -Not -Be 0
            $result.Output | Should -Match '-UpdateManifest'
            (script:Get-FixtureSnapshot $fx.Root) | Should -BeExactly $before
        } finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force
        }
    }

    It "Requires retained support files and maps licensed plugins to compiler and runtime directories" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $manifest = $fx.OriginalManifest | ConvertFrom-Json
            $manifest.artifacts += @(
                @{ id = 'setup'; root = 'fpscCompiler'; path = 'setup.ini'; required = $true }
                @{ id = 'lightmapper'; root = 'fpscCompiler'; path = 'plugins-licensed/LightMapper.dll'; required = $true }
            )
            script:Write-Bytes $fx.ManifestPath ($manifest | ConvertTo-Json -Depth 5)
            $licensed = Join-Path $fx.FpscCompilerDir 'plugins-licensed\LightMapper.dll'
            $runtime = Join-Path $fx.FpscEditorFilesDir 'plugins\LightMapper.dll'
            Remove-Item -LiteralPath $licensed, $runtime
            $result = script:Invoke-SyncTool $fx @('-Sync', '-UpdateManifest')
            $result.ExitCode | Should -Not -Be 0
            $result.Output | Should -Match 'setup.ini'
            Test-Path -LiteralPath $licensed | Should -BeFalse
            $setup = Join-Path $fx.FpscCompilerDir 'setup.ini'
            script:Write-Bytes $setup 'retain-me'
            script:Write-Bytes (Join-Path $fx.BuildBinDir 'plugins\Unlisted.dll') 'unlisted'
            $result = script:Invoke-SyncTool $fx @('-Sync')
            $result.ExitCode | Should -Be 0 -Because $result.Output
            [IO.File]::ReadAllText($setup) | Should -Be 'retain-me'
            [IO.File]::ReadAllText($licensed) | Should -Be 'lightmapper-v2'
            [IO.File]::ReadAllText($runtime) | Should -Be 'lightmapper-v2'
            @(Get-ChildItem -LiteralPath $fx.FpscRoot -Recurse -Filter Unlisted.dll).Count | Should -Be 0
        } finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force
        }
    }

    It "Restores overwritten files and removes newly published files on manifest sharing violation" {
        $fx = script:New-ToolchainFixture
        $missing = Join-Path $fx.FpscProjectFilesDir 'plugins\dbprosystemdebug.dll'
        Remove-Item -LiteralPath $missing
        $before = script:Get-FixtureSnapshot $fx.Root
        $lock = [IO.File]::Open($fx.ManifestPath, 'Open', 'Read', 'Read')
        try {
            $result = script:Invoke-SyncTool $fx @('-Sync', '-UpdateManifest')
            $result.ExitCode | Should -Not -Be 0
            (script:Get-FixtureSnapshot $fx.Root) | Should -BeExactly $before
            [IO.File]::ReadAllText($fx.ManifestPath) | Should -BeExactly $fx.OriginalManifest
            foreach ($dir in $fx.InstallCompilerDir, $fx.FpscCompilerDir) {
                [IO.File]::ReadAllText((Join-Path $dir 'DBPCompiler.exe')) | Should -Be 'compiler-v1'
                [IO.File]::ReadAllText((Join-Path $dir 'plugins\DBProCore.dll')) | Should -Be 'core-v1'
            }
            Test-Path -LiteralPath $missing | Should -BeFalse
            @(Get-ChildItem $fx.Root -Filter '.dbp-sync-*' -Recurse -Force).Count | Should -Be 0
        } finally {
            $lock.Dispose()
            Remove-Item -LiteralPath $fx.Root -Recurse -Force
        }
    }

    It "Fails -Check and reports every drifted binary while skipping legacy-required DarkEXE" {
        $fx = script:New-ToolchainFixture
        try {
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Not -Be 0 -Because "multiple binaries and manifest hashes drifted"
            $res.Output | Should -Match '\[DRIFT\].*DBPCompiler\.exe'
            $res.Output | Should -Match '\[DRIFT\].*DBProCore\.dll'
            $res.Output | Should -Match '\[DRIFT\].*dbprosystemdebug\.dll'
            $res.Output | Should -Match '\[DRIFT\].*plugins-licensed\\LightMapper\.dll'
            $res.Output | Should -Match '\[DRIFT\].*plugins-user\\DBProODEDebug\.dll'
            $res.Output | Should -Match '\[MANIFEST-DRIFT\].*DBPCompiler\.exe'
            $res.Output | Should -Match '\[MANIFEST-DRIFT\].*DBProCore\.dll'
            $res.Output | Should -Match '\[SKIPPED-LEGACY\].*DarkEXE\.exe'
            $res.Output | Should -Not -Match '\[DRIFT\].*fpsc-compiler\\DarkEXE\.exe'
            # Read-only guarantee: files must remain untouched.
            [System.IO.File]::ReadAllText((Join-Path $fx.FpscCompilerDir "DBPCompiler.exe")) |
                Should -Be "compiler-v1"
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Passes -Check when aligned even if legacy-required DarkEXE differs and stale build subdirs exist" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Be 0 -Because $res.Output
            $res.Output | Should -Match '\[SKIPPED-LEGACY\].*DarkEXE\.exe'
            $res.Output | Should -Match 'drift=0'
            $res.Output | Should -Match 'missing=0'
            $res.Output | Should -Match 'manifestDrift=0'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Fails -Check -IncludeLegacyDarkExe when FPSC DarkEXE differs" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check', '-IncludeLegacyDarkExe')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match '\[DRIFT\].*fpsc-compiler\\DarkEXE\.exe'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Fails -Check when only manifest expectedSha256 drifts" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $tampered = $fx.OriginalManifest.Replace($fx.OldCoreHash, ("0" * 64))
            script:Write-Bytes $fx.ManifestPath $tampered
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match '\[MANIFEST-DRIFT\].*DBProCore\.dll'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Fails -Check when a mandatory core binary is missing" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            Remove-Item -LiteralPath (Join-Path $fx.FpscProjectFilesDir "DBProCore.dll") -Force
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match '\[MISSING\].*DBProCore\.dll'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Syncs from bin\\Release\\plugins, preserves lowercase casing, leaves legacy DarkEXE untouched, and updates manifest without reformatting JSON" {
        $fx = script:New-ToolchainFixture
        try {
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Sync', '-UpdateManifest')
            $res.ExitCode | Should -Be 0 -Because $res.Output

            # Fresh plugin outputs come from bin\Release\plugins, NEVER stale plugins-licensed / plugins-user.
            [System.IO.File]::ReadAllText((Join-Path $fx.FpscCompilerDir "plugins-licensed\LightMapper.dll")) |
                Should -Be "lightmapper-v2"
            [System.IO.File]::ReadAllText((Join-Path $fx.FpscCompilerDir "plugins-user\DBProODEDebug.dll")) |
                Should -Be "ode-v2"
            [System.IO.File]::ReadAllText((Join-Path $fx.InstallCompilerDir "plugins-licensed\LightMapper.dll")) |
                Should -Be "lightmapper-v2"
            [System.IO.File]::ReadAllText((Join-Path $fx.InstallCompilerDir "plugins-user\DBProODEDebug.dll")) |
                Should -Be "ode-v2"

            # Install DarkEXE updates; FPSC legacy-required DarkEXE stays untouched.
            [System.IO.File]::ReadAllText((Join-Path $fx.InstallCompilerDir "DarkEXE.exe")) |
                Should -Be "darkexe-v2"
            [System.IO.File]::ReadAllText((Join-Path $fx.FpscCompilerDir "DarkEXE.exe")) |
                Should -Be "darkexe-legacy-retained"

            # Exact lowercase filename casing preserved in every FPSC directory.
            foreach ($dir in @(
                (Join-Path $fx.FpscCompilerDir "plugins"),
                (Join-Path $fx.FpscProjectFilesDir "plugins"),
                (Join-Path $fx.FpscEditorFilesDir "plugins")
            )) {
                $names = @(Get-ChildItem -LiteralPath $dir | ForEach-Object { $_.Name })
                ($names -ccontains "dbprosystemdebug.dll") | Should -Be $true -Because "existing lowercase entry in $dir must not be renamed"
                [System.IO.File]::ReadAllText((Join-Path $dir "dbprosystemdebug.dll")) | Should -Be "system-v2"
            }

            # Manifest updated cleanly with byte-for-byte identical formatting outside the two hashes.
            $newCompilerHash = script:Get-HexSha256 (Join-Path $fx.BuildBinDir "DBPCompiler.exe")
            $newCoreHash = script:Get-HexSha256 (Join-Path $fx.BuildBinDir "plugins\DBProCore.dll")
            $expectedManifest = $fx.OriginalManifest.
                Replace($fx.OldCompilerHash, $newCompilerHash).
                Replace($fx.OldCoreHash, $newCoreHash)
            $actualManifest = [System.IO.File]::ReadAllText($fx.ManifestPath)
            $actualManifest | Should -Be $expectedManifest
            { $actualManifest | ConvertFrom-Json -ErrorAction Stop } | Should -Not -Throw

            # Post-sync -Check must pass cleanly.
            $checkRes = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $checkRes.ExitCode | Should -Be 0 -Because $checkRes.Output
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Syncs FPSC DarkEXE only when -IncludeLegacyDarkExe is explicitly passed" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Sync', '-IncludeLegacyDarkExe')
            $res.ExitCode | Should -Be 0 -Because $res.Output
            [System.IO.File]::ReadAllText((Join-Path $fx.FpscCompilerDir "DarkEXE.exe")) |
                Should -Be "darkexe-v2"
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Rejects -Check combined with -UpdateManifest" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check', '-UpdateManifest')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match 'Parameter set|UpdateManifest'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Fails -Check when a target directory is missing" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            Remove-Item -LiteralPath $fx.FpscEditorFilesDir -Recurse -Force
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match 'FPS Creator Editor\\Files|fpsc-editor-files'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Fails -Check when a plugins subdirectory is missing" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            Remove-Item -LiteralPath (Join-Path $fx.FpscProjectFilesDir "plugins") -Recurse -Force
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match 'plugins'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Fails -Check when the manifest file is missing" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            Remove-Item -LiteralPath $fx.ManifestPath -Force
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match 'Manifest not found'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Fails -Check when manifest expectedSha256 contains uppercase hex" {
        $fx = script:New-ToolchainFixture -Aligned
        try {
            $upperHash = $fx.OldCoreHash.ToUpperInvariant()
            # Ensure fixture actually contains hex letters so uppercase differs.
            if ($upperHash -ceq $fx.OldCoreHash) {
                $upperHash = "A" * 64
            }
            $tampered = $fx.OriginalManifest.Replace($fx.OldCoreHash, $upperHash)
            script:Write-Bytes $fx.ManifestPath $tampered
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Check')
            $res.ExitCode | Should -Not -Be 0
            $res.Output | Should -Match 'lowercase'
        }
        finally {
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    It "Rolls back overwritten files and leaves manifest untouched when a partial -Sync copy fails" {
        $fx = script:New-ToolchainFixture
        $lockedPath = Join-Path $fx.FpscCompilerDir "plugins\LightMapper.dll"
        $lockStream = [System.IO.File]::Open(
            $lockedPath,
            [System.IO.FileMode]::Open,
            [System.IO.FileAccess]::ReadWrite,
            [System.IO.FileShare]::None)
        try {
            $res = script:Invoke-SyncTool -Fixture $fx -ExtraArgs @('-Sync', '-UpdateManifest')
            $res.ExitCode | Should -Not -Be 0 -Because "locked LightMapper.dll must abort sync"

            # Earlier alphabetical targets must be rolled back to v1.
            [System.IO.File]::ReadAllText((Join-Path $fx.FpscCompilerDir "DBPCompiler.exe")) |
                Should -Be "compiler-v1"
            [System.IO.File]::ReadAllText((Join-Path $fx.FpscCompilerDir "plugins\DBProCore.dll")) |
                Should -Be "core-v1"
            [System.IO.File]::ReadAllText((Join-Path $fx.InstallCompilerDir "DBPCompiler.exe")) |
                Should -Be "compiler-v1"
            [System.IO.File]::ReadAllText((Join-Path $fx.InstallCompilerDir "plugins\DBProCore.dll")) |
                Should -Be "core-v1"
            # Manifest must remain completely unchanged.
            [System.IO.File]::ReadAllText($fx.ManifestPath) | Should -Be $fx.OriginalManifest
        }
        finally {
            $lockStream.Dispose()
            Remove-Item -LiteralPath $fx.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}
