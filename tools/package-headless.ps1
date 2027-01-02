#requires -Version 7.0
<#
.SYNOPSIS
Builds a self-contained headless KJ package folder and archive for one platform.

.DESCRIPTION
Copies kj-headless and kj-script with the guide, agent skill, examples, version,
license notices and SHA-256 checksums. The binaries must come from a build whose
notices were copied beside them by CMake (KJ_STATIC_RUNTIME=ON is recommended for
distribution).

    pwsh -File tools/package-headless.ps1 -Headless .local/build/headless-package/bin/kj-headless.exe `
        -Script .local/build/headless-package/bin/kj-script.exe -Out .local/package -Platform windows-x64
#>
param(
    [Parameter(Mandatory)][string]$Headless,
    [Parameter(Mandatory)][string]$Script,
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][ValidateSet('windows-x64', 'linux-x64')][string]$Platform,
    [string]$Revision
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$utf8 = [System.Text.UTF8Encoding]::new($false)

function Resolve-File([string]$Path, [string]$What) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Missing ${What}: $Path" }
    return (Resolve-Path -LiteralPath $Path).Path
}

# Stream copy keeps bytes exact and preserves Unix execute bits on packaged programs.
function Copy-FileExact([string]$From, [string]$To) {
    [IO.Directory]::CreateDirectory((Split-Path -Parent $To)) | Out-Null
    $input = [IO.File]::Open($From, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try {
        $output = [IO.File]::Create($To)
        try { $input.CopyTo($output) } finally { $output.Dispose() }
    } finally {
        $input.Dispose()
    }
    if (!$IsWindows) { [IO.File]::SetUnixFileMode($To, [IO.File]::GetUnixFileMode($From)) }
}

function Copy-DirectoryExact([string]$From, [string]$To) {
    [IO.Directory]::CreateDirectory($To) | Out-Null
    foreach ($directory in [IO.Directory]::GetDirectories($From, '*', [IO.SearchOption]::AllDirectories)) {
        [IO.Directory]::CreateDirectory((Join-Path $To ([IO.Path]::GetRelativePath($From, $directory)))) | Out-Null
    }
    foreach ($file in [IO.Directory]::GetFiles($From, '*', [IO.SearchOption]::AllDirectories)) {
        Copy-FileExact $file (Join-Path $To ([IO.Path]::GetRelativePath($From, $file)))
    }
}

function Get-RequiredGlibc([string[]]$Paths) {
    $readelf = Get-Command readelf -ErrorAction SilentlyContinue
    if (!$readelf) { throw 'readelf is required to measure the Linux package glibc requirement' }
    $best = $null
    foreach ($path in $Paths) {
        $text = (& $readelf.Source --version-info --wide $path 2>&1 | Out-String)
        if ($LASTEXITCODE -ne 0) { throw "readelf failed for $path`: $text" }
        foreach ($match in [regex]::Matches($text, 'GLIBC_(\d+)\.(\d+)')) {
            $version = [version]"$($match.Groups[1].Value).$($match.Groups[2].Value)"
            if ($null -eq $best -or $version -gt $best) { $best = $version }
        }
    }
    if ($null -eq $best) { throw "No GLIBC version requirement found in $($Paths -join ', ')" }
    return "$($best.Major).$($best.Minor)"
}

$Headless = Resolve-File $Headless 'kj-headless'
$Script = Resolve-File $Script 'kj-script'
$expectedHeadless = if ($Platform -eq 'windows-x64') { 'kj-headless.exe' } else { 'kj-headless' }
$expectedScript = if ($Platform -eq 'windows-x64') { 'kj-script.exe' } else { 'kj-script' }
if ((Split-Path -Leaf $Headless) -cne $expectedHeadless) {
    throw "Platform $Platform expects $expectedHeadless, got $(Split-Path -Leaf $Headless)"
}
if ((Split-Path -Leaf $Script) -cne $expectedScript) {
    throw "Platform $Platform expects $expectedScript, got $(Split-Path -Leaf $Script)"
}

$versionText = (& $Headless --version 2>&1 | Out-String).Trim()
if ($LASTEXITCODE -ne 0 -or $versionText -notmatch '^kj-headless\s+(\S+)$') {
    throw "Cannot read the version from $Headless`: $versionText"
}
$version = $Matches[1]
if (!$Revision) {
    $Revision = (& git -C $root rev-parse HEAD 2>$null | Out-String).Trim()
    if ($LASTEXITCODE -ne 0 -or $Revision -notmatch '^[0-9a-f]{7,64}$') { $Revision = 'unknown' }
}

$binDir = Split-Path -Parent $Headless
$requiredNotices = @(
    'LICENSE', 'THIRD_PARTY_NOTICES.md',
    'licenses/signalsmith/stretch-LICENSE.txt', 'licenses/signalsmith/linear-LICENSE.txt',
    'licenses/xiph/ogg-COPYING.txt', 'licenses/xiph/vorbis-COPYING.txt', 'licenses/xiph/flac-COPYING.Xiph.txt',
    'licenses/zstd/LICENSE.txt', 'licenses/lame/COPYING.txt', 'licenses/lame/LICENSE.txt',
    'licenses/lua/LICENSE.txt'
)
foreach ($relative in $requiredNotices) {
    if (!(Test-Path -LiteralPath (Join-Path $binDir $relative) -PathType Leaf)) {
        throw "Missing license notice beside the binaries: $relative"
    }
}
$guide = Resolve-File (Join-Path $root 'docs/engineering/headless-audio.md') 'agent guide'
$skill = Resolve-File (Join-Path $root 'skills/kj-headless/SKILL.md') 'agent skill'
$examples = Join-Path $root 'skills/kj-headless/examples'
if (!(Test-Path -LiteralPath $examples -PathType Container)) { throw "Missing examples: $examples" }

$outRoot = (New-Item -ItemType Directory -Force $Out).FullName
$name = "kj-headless-$version-$Platform"
$stage = Join-Path $outRoot $name
if (Test-Path -LiteralPath $stage) {
    $resolved = (Resolve-Path -LiteralPath $stage).Path
    if ((Split-Path -Parent $resolved) -ne $outRoot) { throw "Refusing to replace $resolved" }
    Remove-Item -LiteralPath $stage -Recurse -Force
}
New-Item -ItemType Directory -Path $stage | Out-Null

Copy-FileExact $Headless (Join-Path $stage $expectedHeadless)
Copy-FileExact $Script (Join-Path $stage $expectedScript)
Copy-DirectoryExact (Join-Path $binDir 'licenses') (Join-Path $stage 'licenses')
Copy-FileExact (Join-Path $binDir 'LICENSE') (Join-Path $stage 'LICENSE')
Copy-FileExact (Join-Path $binDir 'THIRD_PARTY_NOTICES.md') (Join-Path $stage 'THIRD_PARTY_NOTICES.md')
Copy-FileExact $guide (Join-Path $stage 'GUIDE.md')
Copy-DirectoryExact (Join-Path $root 'skills/kj-headless') (Join-Path $stage 'skills/kj-headless')
$versionLines = @("kj-headless $version", "platform: $Platform", "source-revision: $Revision")
if ($Platform -eq 'linux-x64') {
    $versionLines += "glibc: $(Get-RequiredGlibc @($Headless, $Script)) or newer"
}
[IO.File]::WriteAllText((Join-Path $stage 'VERSION.txt'), ($versionLines -join "`n") + "`n", $utf8)

$files = Get-ChildItem -LiteralPath $stage -Recurse -File |
    Where-Object { $_.Name -ne 'SHA256SUMS.txt' } |
    Sort-Object { [IO.Path]::GetRelativePath($stage, $_.FullName).Replace('\', '/') }
$lines = foreach ($file in $files) {
    $relative = [IO.Path]::GetRelativePath($stage, $file.FullName).Replace('\', '/')
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $relative"
}
[IO.File]::WriteAllText((Join-Path $stage 'SHA256SUMS.txt'), ($lines -join "`n") + "`n", $utf8)

$archive = switch ($Platform) {
    'windows-x64' { Join-Path $outRoot "$name.zip" }
    'linux-x64' { Join-Path $outRoot "$name.tar.gz" }
}
if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive -Force }
if ($Platform -eq 'windows-x64') {
    Compress-Archive -LiteralPath $stage -DestinationPath $archive -CompressionLevel Optimal
} else {
    & tar -C $outRoot -czf $archive $name
    if ($LASTEXITCODE -ne 0) { throw "tar failed with exit code $LASTEXITCODE" }
}
$archiveHash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::WriteAllText("$archive.sha256", "$archiveHash  $(Split-Path -Leaf $archive)`n", $utf8)
Write-Output "Packaged $stage"
Write-Output "Archive $archive"
Write-Output "SHA256 $archiveHash"
