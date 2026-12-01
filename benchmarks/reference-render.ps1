#requires -Version 7.0
param(
    [Parameter(Mandatory)] [string] $Executable,
    [ValidateRange(1, 100)] [int] $Iterations = 10
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$binary = (Get-Item -LiteralPath $Executable).FullName
$fixture = Join-Path $root 'tests/fixtures/evening-study.kj'
$reports = Join-Path $root '.local/benchmark-results'
New-Item -ItemType Directory -Force $reports | Out-Null
$wave = Join-Path $reports ("reference-" + [Guid]::NewGuid().ToString('N') + '.wav')
try {
    & $binary render $fixture $wave
    if ($LASTEXITCODE -ne 0) { throw 'Reference render warm-up failed.' }
    $samples = @(foreach ($iteration in 1..$Iterations) {
        $clock = [Diagnostics.Stopwatch]::StartNew()
        & $binary render $fixture $wave
        $clock.Stop()
        if ($LASTEXITCODE -ne 0) { throw "Reference render failed at iteration $iteration." }
        [Math]::Round($clock.Elapsed.TotalMilliseconds, 3)
    })
    $sorted = @($samples | Sort-Object)
    [ordered]@{
        fixture = 'evening-study.kj'
        fixtureSha256 = (Get-FileHash -LiteralPath $fixture).Hash.ToLowerInvariant()
        executableSha256 = (Get-FileHash -LiteralPath $binary).Hash.ToLowerInvariant()
        waveSha256 = (Get-FileHash -LiteralPath $wave).Hash.ToLowerInvariant()
        scope = 'wall-clock CLI process, project load, reference render and file publication'
        milliseconds = $samples
        medianMilliseconds = ($sorted[[Math]::Floor(($Iterations - 1) / 2)] +
                              $sorted[[Math]::Floor($Iterations / 2)]) / 2.0
    } | ConvertTo-Json
} finally {
    if (Test-Path -LiteralPath $wave -PathType Leaf) { Remove-Item -LiteralPath $wave }
}
