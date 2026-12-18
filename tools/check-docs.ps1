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
