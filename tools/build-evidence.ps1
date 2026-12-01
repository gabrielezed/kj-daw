#requires -Version 7.0
param(
    [Parameter(Mandatory)] [string] $Configuration,
    [Parameter(Mandatory)] [string[]] $Artifact,
    [Parameter(Mandatory)] [string] $Output
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = git -C $root rev-parse HEAD
if ($LASTEXITCODE -ne 0) { throw 'Cannot identify source revision.' }
$workingTree = @(git -C $root status --porcelain=v1 -uall)
if ($LASTEXITCODE -ne 0) { throw 'Cannot read working-tree state.' }
$cmakeVersion = cmake --version
if ($LASTEXITCODE -ne 0) { throw 'Cannot identify CMake version.' }
$digests = foreach ($path in $Artifact) {
    $item = Get-Item -LiteralPath $path
    $digest = Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256
    [ordered]@{
        file = $item.Name
        bytes = $item.Length
        sha256 = $digest.Hash.ToLowerInvariant()
    }
}
$record = [ordered]@{
    source = $source
    dirty = $workingTree.Count -gt 0
    configuration = $Configuration
    platform = [Runtime.InteropServices.RuntimeInformation]::OSDescription
    architecture = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
    cmake = $cmakeVersion[0]
    artifacts = @($digests)
}
$destination = [IO.Path]::GetFullPath($Output)
New-Item -ItemType Directory -Force (Split-Path -Parent $destination) | Out-Null
$record | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 -LiteralPath $destination
