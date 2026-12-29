function Get-UncachedSha256 {
    param([Parameter(Mandatory)][string]$Path)
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
}

# Stage and verify every file before publishing. Put the consumer's reference
# last so a failed replacement also restores the files it depends on.
function Publish-DbpFiles {
    param([Parameter(Mandatory)][object[]]$PendingCopies)
    $ErrorActionPreference = 'Stop'
    $applied = New-Object System.Collections.Generic.List[object]
    $rollbackFailed = $false
    try {
        foreach ($op in $PendingCopies) {
            $prefix = Join-Path (Split-Path -Parent $op.DestinationPath) ('.dbp-sync-' + [guid]::NewGuid().ToString('N'))
            $op | Add-Member -NotePropertyName StagePath -NotePropertyValue "$prefix.tmp"
            $op | Add-Member -NotePropertyName BackupPath -NotePropertyValue "$prefix.bak"
            if ($op.SourcePath) {
                [IO.File]::Copy($op.SourcePath, $op.StagePath)
            } else {
                [IO.File]::WriteAllBytes($op.StagePath, $op.Content)
            }
            if ((Get-UncachedSha256 $op.StagePath) -ne $op.SourceHash) {
                throw "Staged hash mismatch for $($op.Display)"
            }
        }

        foreach ($op in $PendingCopies) {
            if ($op.Existed) {
                if ((Get-UncachedSha256 $op.DestinationPath) -ne $op.OldHash) {
                    throw "Target changed during staging: $($op.Display)"
                }
                try {
                    [IO.File]::Replace($op.StagePath, $op.DestinationPath, $op.BackupPath)
                } catch {
                    # ReplaceFile can fail after moving the original to the backup.
                    if ([IO.File]::Exists($op.BackupPath)) { $applied.Add($op) }
                    throw
                }
            } else {
                [IO.File]::Move($op.StagePath, $op.DestinationPath)
            }
            $applied.Add($op)
            if ((Get-UncachedSha256 $op.DestinationPath) -ne $op.SourceHash) {
                throw "Published hash mismatch for $($op.Display)"
            }
        }
    }
    catch {
        $syncError = $_
        for ($r = $applied.Count - 1; $r -ge 0; $r--) {
            $op = $applied[$r]
            try {
                if ($op.Existed) {
                    # Keep the original backup until restoration has been verified.
                    [IO.File]::Copy($op.BackupPath, $op.StagePath, $true)
                    if ([IO.File]::Exists($op.DestinationPath)) {
                        [IO.File]::Replace($op.StagePath, $op.DestinationPath, "$($op.StagePath).old")
                    } else {
                        [IO.File]::Move($op.StagePath, $op.DestinationPath)
                    }
                    if ((Get-UncachedSha256 $op.DestinationPath) -ne $op.OldHash) {
                        throw 'Restored hash mismatch'
                    }
                } else {
                    [IO.File]::Delete($op.DestinationPath)
                }
            }
            catch {
                $rollbackFailed = $true
                Write-Warning "Rollback failed for $($op.DestinationPath): $_"
            }
        }
        throw $syncError
    }
    finally {
        foreach ($op in $PendingCopies) {
            if ($op.PSObject.Properties['StagePath']) {
                Remove-Item -LiteralPath $op.StagePath -Force -ErrorAction SilentlyContinue
                Remove-Item -LiteralPath "$($op.StagePath).old" -Force -ErrorAction SilentlyContinue
            }
            if ($op.PSObject.Properties['BackupPath'] -and [IO.File]::Exists($op.BackupPath)) {
                if ($rollbackFailed) {
                    Write-Warning "Retained backup for $($op.DestinationPath): $($op.BackupPath)"
                } else {
                    Remove-Item -LiteralPath $op.BackupPath -Force -ErrorAction SilentlyContinue
                }
            }
        }
    }
}
