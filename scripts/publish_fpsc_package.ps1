param(
    [Parameter(Mandatory)][string]$ProjectDir,
    [Parameter(Mandatory)][string]$EditorDir,
    [Parameter(Mandatory)][string]$Artifact,
    [Parameter(Mandatory)][string]$Package
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'DbpFilePublication.ps1')

$copies = foreach ($name in $Package, "$Artifact.exe", "$Artifact.dbpakref") {
    if ([IO.Path]::GetFileName($name) -ne $name) { throw "Expected a file name: $name" }
    $source = Join-Path $ProjectDir $name
    $destination = Join-Path $EditorDir $name
    $sourceHash = Get-UncachedSha256 $source
    $exists = [IO.File]::Exists($destination)
    $oldHash = if ($exists) { Get-UncachedSha256 $destination }
    if ($sourceHash -ne $oldHash) {
        [pscustomobject]@{
            Display = $name
            SourcePath = $source
            DestinationPath = $destination
            SourceHash = $sourceHash
            OldHash = $oldHash
            Existed = $exists
        }
    }
}
if ($copies) { Publish-DbpFiles -PendingCopies $copies }
