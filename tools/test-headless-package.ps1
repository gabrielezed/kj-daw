#requires -Version 7.0
<#
.SYNOPSIS
Verifies a packaged kj-headless archive from a clean extraction directory.

.DESCRIPTION
Checks the archive layout, version, checksums and license notices, then runs the
four guide examples with only the packaged programs and example scripts. Run from
the repository with:

    pwsh -File tools/test-headless-package.ps1 -Archive .local/package/kj-headless-0.1.0-alpha.6-windows-x64.zip
#>
param(
    [Parameter(Mandatory)][string]$Archive
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$Archive = (Resolve-Path -LiteralPath $Archive).Path
$temp = Join-Path ([IO.Path]::GetTempPath()) ("kj-headless-test-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null

function Assert-True([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function Get-WavInfo([string]$Path) {
    $Path = (Resolve-Path -LiteralPath $Path).Path
    $bytes = [IO.File]::ReadAllBytes($Path)
    Assert-True ($bytes.Length -ge 44) "Not a WAV file: $Path"
    Assert-True ([Text.Encoding]::ASCII.GetString($bytes, 0, 4) -eq 'RIFF') "Missing RIFF header: $Path"
    Assert-True ([Text.Encoding]::ASCII.GetString($bytes, 8, 4) -eq 'WAVE') "Missing WAVE header: $Path"
    $channels = 0; $rate = 0; $bits = 0; $block = 0; $data = -1
    $loopCount = 0; $loopStart = -1; $loopEnd = -1
    $pos = 12
    while ($pos + 8 -le $bytes.Length) {
        $id = [Text.Encoding]::ASCII.GetString($bytes, $pos, 4)
        $size = [BitConverter]::ToUInt32($bytes, $pos + 4)
        if ($id -eq 'fmt ') {
            $channels = [BitConverter]::ToUInt16($bytes, $pos + 10)
            $rate = [BitConverter]::ToUInt32($bytes, $pos + 12)
            $block = [BitConverter]::ToUInt16($bytes, $pos + 20)
            $bits = [BitConverter]::ToUInt16($bytes, $pos + 22)
        } elseif ($id -eq 'smpl') {
            $loopCount = [BitConverter]::ToUInt32($bytes, $pos + 8 + 28)
            $loopStart = [BitConverter]::ToUInt32($bytes, $pos + 8 + 44)
            $loopEnd = [BitConverter]::ToUInt32($bytes, $pos + 8 + 48)
        } elseif ($id -eq 'data') {
            $data = $size
            break
        }
        $pos += 8 + $size + ($size % 2)
    }
    Assert-True ($data -ge 0 -and $block -gt 0) "WAV has no fmt/data chunk: $Path"
    [pscustomobject]@{ Channels = $channels; Rate = $rate; Bits = $bits; Frames = $data / $block; Bytes = $bytes.Length; LoopCount = $loopCount; LoopStart = $loopStart; LoopEnd = $loopEnd }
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

try {
    if ($Archive -match '\.zip$') {
        Expand-Archive -LiteralPath $Archive -DestinationPath $temp
    } elseif ($Archive -match '\.tar\.gz$') {
        & tar -xzf $Archive -C $temp
        if ($LASTEXITCODE -ne 0) { throw "tar failed with exit code $LASTEXITCODE" }
    } else {
        throw "Expected a .zip or .tar.gz archive: $Archive"
    }
    $roots = @(Get-ChildItem -LiteralPath $temp -Directory)
    Assert-True ($roots.Count -eq 1) "The archive must contain one package folder"
    $package = $roots[0].FullName
    $exeName = if ($IsWindows) { 'kj-headless.exe' } else { 'kj-headless' }
    $scriptName = if ($IsWindows) { 'kj-script.exe' } else { 'kj-script' }
    $exe = Join-Path $package $exeName
    Assert-True (Test-Path -LiteralPath $exe -PathType Leaf) "Missing $exeName"
    Assert-True (Test-Path -LiteralPath (Join-Path $package $scriptName) -PathType Leaf) "Missing $scriptName"

    Push-Location $package
    try {
        $required = @(
            'GUIDE.md', 'VERSION.txt', 'SHA256SUMS.txt', 'LICENSE', 'THIRD_PARTY_NOTICES.md',
            'licenses/signalsmith/stretch-LICENSE.txt', 'licenses/signalsmith/linear-LICENSE.txt',
            'licenses/xiph/ogg-COPYING.txt', 'licenses/xiph/vorbis-COPYING.txt', 'licenses/xiph/flac-COPYING.Xiph.txt',
            'licenses/zstd/LICENSE.txt', 'licenses/lame/COPYING.txt', 'licenses/lame/LICENSE.txt',
            'licenses/lua/LICENSE.txt',
            'skills/kj-headless/SKILL.md',
            'skills/kj-headless/examples/impact.lua',
            'skills/kj-headless/examples/interface.lua',
            'skills/kj-headless/examples/loop.lua',
            'skills/kj-headless/examples/batch.json',
            'skills/kj-headless/examples/layered.lua'
        )
        foreach ($file in $required) {
            Assert-True (Test-Path -LiteralPath $file -PathType Leaf) "Package is missing $file"
        }

        $listed = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($line in Get-Content -LiteralPath 'SHA256SUMS.txt') {
            if ($line -notmatch '^([0-9a-f]{64})  (.+)$') { throw "Malformed checksum line: $line" }
            $relative = $Matches[2]
            $hash = $Matches[1]
            Assert-True (Test-Path -LiteralPath $relative -PathType Leaf) "Checksum names missing file $relative"
            $actual = (Get-FileHash -LiteralPath $relative -Algorithm SHA256).Hash.ToLowerInvariant()
            Assert-True ($actual -eq $hash) "Checksum mismatch for $relative"
            [void]$listed.Add($relative.Replace('\', '/'))
        }
        $present = Get-ChildItem -LiteralPath . -Recurse -File | ForEach-Object {
            [IO.Path]::GetRelativePath($package, $_.FullName).Replace('\', '/')
        }
        foreach ($file in $present) {
            if ($file -ne 'SHA256SUMS.txt') {
                Assert-True ($listed.Contains($file)) "Unlisted package file: $file"
            }
        }

        $versionText = Get-Content -LiteralPath 'VERSION.txt' -Raw
        $versionLine = (Get-Content -LiteralPath 'VERSION.txt' -TotalCount 1).Trim()
        $version = (& $exe --version | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "kj-headless --version failed" }
        Assert-True ($version -match '^kj-headless (\S+)$') "Unexpected version output: $version"
        Assert-True ($versionLine -eq $version) "VERSION.txt ($versionLine) disagrees with the binary ($version)"

        if ($IsLinux) {
            $glibc = Get-RequiredGlibc @($exe, (Join-Path $package $scriptName))
            Assert-True ($versionText -match "(?m)^glibc: $([regex]::Escape($glibc)) or newer$") "VERSION.txt must state glibc $glibc or newer"
            Assert-True ((Get-Content -LiteralPath 'GUIDE.md' -Raw).Contains("glibc $glibc or newer")) "GUIDE.md must state glibc $glibc or newer"
            Assert-True ((Get-Content -LiteralPath 'skills/kj-headless/SKILL.md' -Raw).Contains("glibc $glibc or newer")) "SKILL.md must state glibc $glibc or newer"
        } else {
            Assert-True ($versionText -notmatch '(?m)^glibc:') 'Windows package must not state a glibc requirement'
        }

        function Invoke-Headless([string[]]$Arguments, [switch]$Raw) {
            $err = Join-Path $temp 'stderr.txt'
            $out = & $exe @Arguments 2> $err
            $code = $LASTEXITCODE
            if ($code -ne 0) {
                $message = Get-Content -LiteralPath $err -Raw -ErrorAction SilentlyContinue
                throw "kj-headless $($Arguments -join ' ') failed ($code): $message"
            }
            if ($Raw) { return $out }
            return ($out -join "`n")
        }

        New-Item -ItemType Directory -Force work, out | Out-Null
        $firstHashes = @{}
        for ($pass = 1; $pass -le 2; $pass++) {
            Invoke-Headless @('new', 'work/empty.kj', 'Headless examples', '--overwrite') | Out-Null
            Assert-True (Test-Path -LiteralPath 'work/empty.kj' -PathType Leaf) "new did not write the project"

            $discovery = Invoke-Headless @('discover-routing') | ConvertFrom-Json -Depth 64
            Assert-True ($discovery.commands.Count -gt 0) "discover-routing returned no operations"
            $annotations = Invoke-Headless @('discover-script')
            Assert-True ($annotations -match 'function kj\.tracks\.add') "discover-script returned no annotations"

            # One impact with variations.
            Invoke-Headless @('script', 'work/empty.kj', 'skills/kj-headless/examples/impact.lua', 'work/impact-1.kj', '--seed', '101', '--overwrite') | Out-Null
            $impact1Report = Invoke-Headless @('render', 'work/impact-1.kj', 'out/impact-1.wav', '--stereo', '--tail', 'trim', '--report', '--loudness', '--overwrite') | ConvertFrom-Json -Depth 32
            $impact1 = Get-WavInfo 'out/impact-1.wav'
            Assert-True ($impact1.Channels -eq 2 -and $impact1.Rate -eq 48000 -and $impact1.Frames -gt 0) "Unexpected impact WAV shape"
            Assert-True ($impact1Report.clippedSamples -eq 0) "Impact 1 clipped"

            Invoke-Headless @('script', 'work/empty.kj', 'skills/kj-headless/examples/impact.lua', 'work/impact-2.kj', '--seed', '202', '--overwrite') | Out-Null
            Invoke-Headless @('render', 'work/impact-2.kj', 'out/impact-2.wav', '--stereo', '--tail', 'trim', '--report', '--loudness', '--overwrite') | Out-Null
            $hashes = @{}
            $hashes['impact1'] = (Get-FileHash 'out/impact-1.wav' -Algorithm SHA256).Hash
            $hashes['impact2'] = (Get-FileHash 'out/impact-2.wav' -Algorithm SHA256).Hash
            Assert-True ($hashes['impact1'] -ne $hashes['impact2']) "Different impact seeds gave the same file"

            Invoke-Headless @('script', 'work/empty.kj', 'skills/kj-headless/examples/impact.lua', 'work/impact-repeat.kj', '--seed', '101', '--overwrite') | Out-Null
            Invoke-Headless @('render', 'work/impact-repeat.kj', 'out/impact-repeat.wav', '--stereo', '--tail', 'trim', '--overwrite') | Out-Null
            $hashes['impactRepeat'] = (Get-FileHash 'out/impact-repeat.wav' -Algorithm SHA256).Hash
            Assert-True ($hashes['impact1'] -eq $hashes['impactRepeat']) "Repeated impact run was not byte-identical"

            # One interface sound, WAV and OGG.
            Invoke-Headless @('script', 'work/empty.kj', 'skills/kj-headless/examples/interface.lua', 'work/interface.kj', '--overwrite') | Out-Null
            $interfaceReport = Invoke-Headless @('render', 'work/interface.kj', 'out/interface.wav', '--stereo', '--tail', 'trim', '--report', '--loudness', '--overwrite') | ConvertFrom-Json -Depth 32
            $interface = Get-WavInfo 'out/interface.wav'
            Assert-True ($interface.Channels -eq 2 -and $interface.Rate -eq 48000 -and $interface.Frames -gt 0) "Unexpected interface WAV shape"
            Assert-True ($interfaceReport.clippedSamples -eq 0) "Interface sound clipped"
            Invoke-Headless @('render', 'work/interface.kj', 'out/interface.ogg', '--stereo', '--tail', 'trim', '--file-format', 'ogg', '--quality', '6', '--report', '--overwrite') | Out-Null
            $ogg = [IO.File]::ReadAllBytes((Join-Path $package 'out/interface.ogg'))
            Assert-True ($ogg.Length -gt 4 -and [Text.Encoding]::ASCII.GetString($ogg, 0, 4) -eq 'OggS') "Interface OGG is not an Ogg stream"
            $monoReport = Invoke-Headless @('render', 'work/interface.kj', 'out/interface-mono.wav', '--mono', '--tail', 'trim', '--lufs', '-24', '--report', '--overwrite') | ConvertFrom-Json -Depth 32
            $mono = Get-WavInfo 'out/interface-mono.wav'
            Assert-True ($mono.Channels -eq 1 -and $mono.Rate -eq 48000 -and $mono.Frames -gt 0) "Unexpected interface mono WAV shape"
            Assert-True ([Math]::Abs([double]$monoReport.integratedLufs + 24) -le 0.05 -and $monoReport.targetCapped -eq $false) "Mono loudness target was not met"
            $hashes['interfaceWav'] = (Get-FileHash 'out/interface.wav' -Algorithm SHA256).Hash
            $hashes['interfaceOgg'] = (Get-FileHash 'out/interface.ogg' -Algorithm SHA256).Hash
            $hashes['interfaceMono'] = (Get-FileHash 'out/interface-mono.wav' -Algorithm SHA256).Hash

            # One seamless music loop: periodic render, exact length, loop points and no clipping.
            Invoke-Headless @('script', 'work/empty.kj', 'skills/kj-headless/examples/loop.lua', 'work/loop.kj', '--overwrite') | Out-Null
            $loopReport = Invoke-Headless @('render', 'work/loop.kj', 'out/loop.wav', '--stereo', '--loop', '--section', 'Loop', '--tail', 'cut', '--report', '--loudness', '--overwrite') | ConvertFrom-Json -Depth 32
            $loop = Get-WavInfo 'out/loop.wav'
            Assert-True ($loop.Channels -eq 2 -and $loop.Rate -eq 48000 -and $loop.Bits -eq 16) "Unexpected loop WAV format"
            Assert-True ($loop.Frames -eq 480000 -and $loopReport.loopFrames -eq 480000) "Loop is $($loop.Frames) frames, expected 480000"
            Assert-True ($loopReport.clippedSamples -eq 0) "Loop clipped"
            Assert-True ($loopReport.loop -eq $true -and $loopReport.loopPassDifference -eq 0 -and $loopReport.loopWarnings.Count -eq 0) "Loop report is not steady: $($loopReport | ConvertTo-Json -Compress)"
            Assert-True ($loop.LoopCount -eq 1 -and $loop.LoopStart -eq 0 -and $loop.LoopEnd -eq 479999) "WAV loop points are missing or wrong"
            $hashes['loop'] = (Get-FileHash 'out/loop.wav' -Algorithm SHA256).Hash
            $monoLoopReport = Invoke-Headless @('render', 'work/loop.kj', 'out/loop-mono.wav', '--mono', '--loop', '--section', 'Loop', '--lufs', '-20', '--report', '--overwrite') | ConvertFrom-Json -Depth 32
            $monoLoop = Get-WavInfo 'out/loop-mono.wav'
            Assert-True ($monoLoop.Channels -eq 1 -and $monoLoop.Frames -eq 480000 -and $monoLoop.LoopCount -eq 1 -and $monoLoop.LoopStart -eq 0 -and $monoLoop.LoopEnd -eq 479999) "Mono loop WAV shape or loop points are wrong"
            Assert-True ([Math]::Abs([double]$monoLoopReport.integratedLufs + 20) -le 0.05 -and $monoLoopReport.loopPassDifference -eq 0 -and $monoLoopReport.loopWarnings.Count -eq 0) "Mono loop target or steadiness failed"
            $hashes['loopMono'] = (Get-FileHash 'out/loop-mono.wav' -Algorithm SHA256).Hash

            # Many assets from one description: ordered manifest, hashes and measures.
            $batchReport = Invoke-Headless @('batch', 'skills/kj-headless/examples/batch.json', '--jobs', '2', '--overwrite') | ConvertFrom-Json -Depth 64
            Assert-True ($batchReport.status -eq 'ok' -and $batchReport.counts.total -eq 3 -and $batchReport.counts.ok -eq 3 -and $batchReport.counts.failed -eq 0) "Batch did not succeed: $($batchReport | ConvertTo-Json -Compress -Depth 8)"
            Assert-True ($batchReport.assets.Count -eq 3) "Batch manifest has the wrong asset count"
            Assert-True (Test-Path -LiteralPath 'out/batch/manifest.json' -PathType Leaf) "Batch did not write out/batch/manifest.json"
            foreach ($asset in $batchReport.assets) {
                Assert-True ($asset.status -eq 'ok' -and $asset.sha256 -match '^[0-9a-f]{64}$') "Bad batch asset entry: $($asset.name)"
                $batchFile = Join-Path $package ($asset.file.Replace('/', [IO.Path]::DirectorySeparatorChar))
                Assert-True (Test-Path -LiteralPath $batchFile -PathType Leaf) "Missing batch asset file: $batchFile"
                $actual = (Get-FileHash -LiteralPath $batchFile -Algorithm SHA256).Hash.ToLowerInvariant()
                Assert-True ($actual -eq $asset.sha256) "Batch manifest hash does not match $($asset.file)"
                Assert-True ($asset.measures.frames -gt 0 -and $asset.warnings.Count -eq 0) "Batch measures or warnings are wrong for $($asset.name)"
                $hashes["batch-$($asset.name)"] = $actual
            }
            $hashes['batchManifest'] = (Get-FileHash -LiteralPath 'out/batch/manifest.json' -Algorithm SHA256).Hash

            # One layered track: mix and one post-effects file per layer.
            Invoke-Headless @('script', 'work/empty.kj', 'skills/kj-headless/examples/layered.lua', 'work/layered.kj', '--overwrite') | Out-Null
            $mixReport = Invoke-Headless @('render', 'work/layered.kj', 'out/layered.wav', '--stereo', '--tail', 'trim', '--report', '--loudness', '--overwrite') | ConvertFrom-Json -Depth 32
            $mix = Get-WavInfo 'out/layered.wav'
            Assert-True ($mix.Channels -eq 2 -and $mix.Rate -eq 48000 -and $mix.Frames -gt 0) "Unexpected layered mix WAV shape"
            Assert-True ($mixReport.clippedSamples -eq 0) "Layered mix clipped"
            $layersReport = Invoke-Headless @('render', 'work/layered.kj', 'out/layers', '--stereo', '--tracks', 'all', '--tail', 'trim', '--report', '--keep-both') | ConvertFrom-Json -Depth 32
            Assert-True ($layersReport.addsUpToMix -eq $true) "Layered files do not add up to the mix"
            $layersFolder = if ($pass -eq 1) { 'out/layers' } else { "out/layers $pass" }
            $layerFiles = @(Get-ChildItem -LiteralPath $layersFolder -File -Filter '*.wav')
            Assert-True ($layerFiles.Count -eq 5) "Expected 5 layered WAV files in $layersFolder, found $($layerFiles.Count)"
            foreach ($file in $layerFiles) {
                $info = Get-WavInfo $file.FullName
                Assert-True ($info.Channels -eq 2 -and $info.Rate -eq 48000 -and $info.Frames -gt 0) "Unexpected layer WAV shape: $($file.Name)"
            }
            $hashes['mix'] = (Get-FileHash 'out/layered.wav' -Algorithm SHA256).Hash
            $hashes['layers'] = (@($layerFiles | Sort-Object Name | ForEach-Object {
                "$($_.Name):$((Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash)"
            }) -join "`n")

            if ($pass -eq 1) {
                $firstHashes = $hashes
                $err = Join-Path $temp 'refusal.txt'
                $out = & $exe new work/empty.kj 'Refused' 2> $err
                Assert-True ($LASTEXITCODE -ne 0 -and (Get-Content -LiteralPath $err -Raw) -match '^conflict:') 'new without --overwrite must refuse an existing project'
            } else {
                foreach ($key in $firstHashes.Keys) {
                    Assert-True ($hashes[$key] -eq $firstHashes[$key]) "Second guide run changed $key"
                }
            }
        }

        Write-Output "PASS package $($roots[0].Name): checksums, notices, version $version, four examples, mono delivery, stereo/mono loop export and batch manifest twice"
    } finally {
        Pop-Location
    }
} finally {
    Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
