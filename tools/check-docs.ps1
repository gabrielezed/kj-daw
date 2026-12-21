#requires -Version 7.0
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'check-wiki.ps1')
$root = Split-Path -Parent $PSScriptRoot
$checked = 0
$missing = @()
$files = Get-ChildItem -LiteralPath (Join-Path $root 'docs') -Filter '*.md' -Recurse -File
$files += Get-ChildItem -LiteralPath $root -Filter '*.md' -File
foreach ($file in $files) {
    $markdown = Get-Content -Raw -LiteralPath $file.FullName
    foreach ($match in [regex]::Matches($markdown, '\]\((?<target>[^\s)]+)\)')) {
        $target = $match.Groups['target'].Value
        if ($target -match '^(?:[a-z][a-z0-9+.-]*:|#)') { continue }
        $relative = [Uri]::UnescapeDataString(($target -split '#', 2)[0])
        $checked++
        if (!(Test-Path -LiteralPath (Join-Path $file.DirectoryName $relative))) {
            $missing += "$($file.Name) -> $target"
        }
    }
}
if ($missing.Count -gt 0) { throw "Broken repository links: $($missing -join ', ')" }
Write-Output "Checked $checked relative documentation links."

# Stale references mislead agents more than missing ones, so each class below fails the check.
$problems = @()
$adrs = @{}
foreach ($record in 'docs/decisions', 'docs/archive' | ForEach-Object { Get-ChildItem -LiteralPath (Join-Path $root $_) -Filter '0*.md' -File }) {
    $adrs['ADR-' + $record.Name.Substring(1, 3)] = $true
}
$paths = 0
foreach ($file in $files) {
    $markdown = Get-Content -Raw -LiteralPath $file.FullName
    $name = [IO.Path]::GetRelativePath($root, $file.FullName) -replace '\\', '/'
    foreach ($match in [regex]::Matches($markdown, '\bADR-\d{3}\b')) {
        if (!$adrs.ContainsKey($match.Value)) { $problems += "$name names missing $($match.Value)" }
    }
    # Backticked repository paths, for example `modules/api/registry.cpp` or `modules/ui/core/Floating*`.
    foreach ($match in [regex]::Matches($markdown, '`(?<path>(?:apps|benchmarks|cmake|docs|modules|providers|services|tests|tools)/[^`\s]+)`')) {
        $paths++
        if (!(Test-Path -Path (Join-Path $root $match.Groups['path'].Value))) {
            $problems += "$name names missing path $($match.Groups['path'].Value)"
        }
    }
}

# The reading path is what every agent loads first. Keep it short and away from archived material.
$budgets = [ordered]@{
    'AGENTS.md' = 1000
    'docs/agents/current-state.md' = 550
    'docs/agents/handoff.md' = 350
    'docs/roadmap/active-milestone.md' = 300
}
foreach ($entry in $budgets.GetEnumerator()) {
    $markdown = Get-Content -Raw -LiteralPath (Join-Path $root $entry.Key)
    $words = ($markdown -split '\s+' | Where-Object { $_ }).Count
    if ($words -gt $entry.Value) {
        $problems += "$($entry.Key) has $words words, over its budget of $($entry.Value). Move history to git or docs/archive."
    }
    if ($markdown -match '\]\([^)]*archive/') { $problems += "$($entry.Key) links into docs/archive" }
}

if ($problems.Count -gt 0) { throw "Stale documentation:`n$($problems -join "`n")" }
Write-Output "Checked ADR references, $paths repository paths and reading-path budgets."
