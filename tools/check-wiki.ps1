#requires -Version 7.0
$ErrorActionPreference = 'Stop'
$wiki = Join-Path $PSScriptRoot '../docs/wiki'
$index = Get-Content -Raw (Join-Path $wiki 'README.md')
$pages = @(Get-ChildItem $wiki -File -Filter '*.md' | Where-Object BaseName -NotIn 'README','log')
$ids = @{}
$titles = @{}
foreach ($file in $pages) {
    $body = Get-Content -Raw -LiteralPath $file.FullName
    $title = [regex]::Matches($body, '(?m)^# (.+?)\r?$')
    if ($title.Count -ne 1 -or $titles.ContainsKey($title[0].Groups[1].Value)) {
        throw "$file missing or duplicate title"
    }
    $titles[$title[0].Groups[1].Value] = $true
    $fields = @{}
    foreach ($key in 'ID','Category','Scope','Reviewed','Implementation','Evidence','Sources','Related','Limits','Open','Currency') {
        $rows = [regex]::Matches($body, "(?m)^- " + $key + ': (\S[^\r\n]*)')
        if ($rows.Count -ne 1) { throw "$file requires one $key" }
        $fields[$key] = $rows[0].Groups[1].Value
    }
    $id = $fields.ID
    if ($id -cnotmatch '^[a-z][a-z0-9]*(-[a-z0-9]+)*$' -or $ids.ContainsKey($id) -or $file.BaseName -cne $id) {
        throw "$file invalid or duplicate ID $id"
    }
    $ids[$id] = $true
    if (!$index.Contains("]($id.md)")) { throw "$file missing from index" }
    if ($fields.Category -cnotin 'product','system','review' -or
        $fields.Implementation -cnotin 'planned','partial','implemented','unknown' -or
        $fields.Reviewed -cnotmatch '^[a-f0-9]{40}$' -or
        $fields.Currency -cnotmatch '^(current|(stale|superseded) .+)$') { throw "$file invalid metadata" }
    if ($fields.Sources -notmatch '\]\(\.\./[^)]+\)' -or
        $fields.Related -notmatch '\]\([a-z0-9-]+\.md\)' -or
        $fields.Evidence -notmatch '(^NOT RUN |^BLOCKED |\]\(\.\./(verification|design)/[^)]+\))') {
        throw "$file missing provenance, evidence or relation"
    }
    if ($fields.Currency -ne 'current') { Write-Warning "$id $($fields.Currency)" }
}
if (!$pages.Count) { throw 'Empty wiki' }
& (Join-Path $PSScriptRoot 'check-docs.ps1')
Write-Output "Checked $($pages.Count) knowledge pages. Review source drift and meaning manually."
