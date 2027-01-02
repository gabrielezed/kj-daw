#requires -Version 7.0
<#
.SYNOPSIS
Generates docs/agents/generated-state.md from the built kj-headless binary and the MCP worker routes.

.DESCRIPTION
The file lists facts an agent would otherwise read from hand-written prose that goes stale: versions,
discovery profiles and their operation counts, the operations of the widest profile, queries, device
providers, headless commands and MCP tools. With -Check the script fails when the committed file differs
from what the binary reports, so CI rejects a stale copy. Regenerate with:

    pwsh -File tools/generate-agent-state.ps1 -Headless .local/build/release/bin/kj-headless
#>
param(
    [Parameter(Mandatory)] [string] $Headless,
    [string] $Output,
    [switch] $Check
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (!$Output) { $Output = Join-Path $root 'docs/agents/generated-state.md' }
$Headless = (Resolve-Path -LiteralPath $Headless).Path

function Format-Code([object[]] $Values) { ($Values | ForEach-Object { '`' + $_ + '`' }) -join ', ' }

function Invoke-Headless([string[]] $Arguments) {
    $text = & $Headless @Arguments 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0 -and $Arguments.Count -gt 0) { throw "kj-headless $($Arguments -join ' ') failed: $text" }
    return $text
}

$version = (Invoke-Headless @('--version')).Trim()
$profiles = 'discover', 'discover-production', 'discover-devices', 'discover-assets', 'discover-patterns', 'discover-routing'
$catalogs = [ordered]@{}
foreach ($name in $profiles) { $catalogs[$name] = Invoke-Headless @($name) | ConvertFrom-Json -Depth 64 }
$widest = $catalogs.GetEnumerator() | Sort-Object { $_.Value.commands.Count } -Descending | Select-Object -First 1

$scratch = Join-Path ([IO.Path]::GetTempPath()) ("kj-state-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $scratch | Out-Null
try {
    $project = Join-Path $scratch 'probe.kj'
    Invoke-Headless @('new', $project, 'Probe') | Out-Null
    $header = (Get-Content -LiteralPath $project -TotalCount 1).Trim()
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force
}

# The usage text is printed when no command is given; it exits non-zero by design.
$usage = & $Headless 2>&1 | Out-String
$commands = [regex]::Matches($usage, '(?m)^kj-headless (.+?)\s*$') | ForEach-Object { $_.Groups[1].Value }

# Run the worker's route builder against the desktop method table. Disable
# test caching because the C++ source lies outside the Go module.
Push-Location (Join-Path $root 'services/mcp-worker')
try {
    $inventory = & go test -count=1 -run '^TestDesktopInventory$' -v ./internal/tools
    if ($LASTEXITCODE) { throw "Cannot generate MCP inventory: $inventory" }
    $toolLine = $inventory | Where-Object { $_ -like 'KJ_MCP_TOOLS *' }
    if (!$toolLine) { throw 'Worker emitted no MCP inventory' }
    $tools = ($toolLine -split ' ') | Select-Object -Skip 1
} finally {
    Pop-Location
}

# API-012: the desktop action manifest. Every command type the desktop constructs must map to a registered
# operation or be one of the justified local commands below; generation fails otherwise.
$justified = [ordered]@{
    'AdmitAudioAsset' = 'Import of a local file the musician chose or dropped. File authority stays local (security exception); agents add audio through host-rendered operations such as `audio-regions.glue`.'
    'ReattachAudioAsset' = 'Restore of an unavailable asset from a local file the musician chose. Same file-authority exception.'
    'CheckpointDeviceState' = 'Capture of an instrument state edited in a plug-in''s own editor (opaque provider checkpoint). Parameter edits remain public through `devices.set-parameter`.'
    'CheckpointInsertState' = 'Capture of an effect state edited in a plug-in''s own editor (opaque provider checkpoint). Parameter edits remain public through `inserts.set-parameter`.'
}
$apiSource = Get-Content -Raw -LiteralPath (Join-Path $root 'modules/api/api.cpp')
$operationOf = @{}
foreach ($match in [regex]::Matches($apiSource, '(?s)operation<\[\]\(Input& r\)\s*\{(.*?)\}>\(\s*"([a-z.-]+)"')) {
    $type = [regex]::Match($match.Groups[1].Value, 'return\s+(?:\w+\(r, )?(\w+)\s*\{')
    if (!$type.Success) { throw "Cannot find the command type of operation $($match.Groups[2].Value)" }
    if (!$operationOf.ContainsKey($type.Groups[1].Value)) { $operationOf[$type.Groups[1].Value] = [Collections.Generic.List[string]]::new() }
    $operationOf[$type.Groups[1].Value].Add($match.Groups[2].Value)
}
$sessionSource = Get-Content -Raw -LiteralPath (Join-Path $root 'modules/commands/include/kj/session.hpp')
$commandTypes = ([regex]::Match($sessionSource, '(?s)using CommandVariant = std::variant<(.*?)>;').Groups[1].Value -split ',') | ForEach-Object { $_.Trim() }
$uiRoot = Join-Path $root 'modules/ui'
$actions = [ordered]@{}
# Commands are detected where the desktop brace-initializes them, the style the desktop uses.
$uiFiles = Get-ChildItem -LiteralPath $uiRoot -Recurse -File -Include *.cpp, *.hpp |
    ForEach-Object { [pscustomobject]@{ Path = $_.FullName; Relative = [IO.Path]::GetRelativePath($root, $_.FullName) -replace '\\', '/' } } |
    Sort-Object Relative -CaseSensitive
foreach ($file in $uiFiles) {
    $source = Get-Content -Raw -LiteralPath $file.Path
    $used = @($commandTypes | Where-Object { $source -match "\b$_\s*\{" })
    if ($used.Count -eq 0) { continue }
    $actions[$file.Relative] = $used
}
$desktopTypes = @($actions.Values | ForEach-Object { $_ } | Sort-Object -Unique)
$unjustified = @($desktopTypes | Where-Object { !$operationOf.ContainsKey($_) -and !$justified.Contains($_) })
if ($unjustified.Count) { throw "Desktop commands without a public operation or a justified exception: $($unjustified -join ', ')" }
$stale = @($justified.Keys | Where-Object { $operationOf.ContainsKey($_) })
if ($stale.Count) { throw "Justified local commands that are now registered: $($stale -join ', ')" }

$lines = [Collections.Generic.List[string]]::new()
$lines.Add('# Generated state')
$lines.Add('')
$lines.Add('Generated by `tools/generate-agent-state.ps1` from `kj-headless` and the MCP worker routes. Do not edit by hand. CI fails when this file differs from the build. Trust it over prose elsewhere.')
$lines.Add('')
$lines.Add('| Fact | Value |')
$lines.Add('| --- | --- |')
$lines.Add("| Headless version | ``$version`` |")
$lines.Add("| Project file header | ``$header`` |")
$lines.Add("| API version | $($widest.Value.apiVersion) |")
$lines.Add("| Ticks per quarter | $($widest.Value.ticksPerQuarter) |")
$lines.Add("| Batch limits | $($widest.Value.maxBatch) records of at most $($widest.Value.maxRecordBytes) bytes |")
$lines.Add("| Transactions | $($widest.Value.transactions -join ', ') |")
$lines.Add('')
$lines.Add('## Discovery profiles')
$lines.Add('')
$lines.Add('Older profiles stay for older clients. New clients use the widest.')
$lines.Add('')
$lines.Add('| Command | Operations | Queries |')
$lines.Add('| --- | --- | --- |')
foreach ($entry in $catalogs.GetEnumerator()) {
    $lines.Add("| ``$($entry.Key)`` | $($entry.Value.commands.Count) | $(@($entry.Value.queries).Count) |")
}
$lines.Add('')
$lines.Add("## Operations in ``$($widest.Key)``")
$lines.Add('')
$lines.Add('An arrow names the entity whose ID is the main result.')
$lines.Add('')
$creates = @{}
foreach ($command in $widest.Value.commands) { if ($command.creates) { $creates[$command.name] = $command.creates } }
$groups = $widest.Value.commands | ForEach-Object { $_.name } | Group-Object { ($_ -split '\.', 2)[0] } | Sort-Object Name
foreach ($group in $groups) {
    $names = $group.Group | Sort-Object | ForEach-Object {
        $name = ($_ -split '\.', 2)[1]
        if ($creates.ContainsKey($_)) { "$name → $($creates[$_])" } else { $name }
    }
    $lines.Add("- **$($group.Name)**: $($names -join ', ')")
}
$lines.Add('')
$lines.Add("Queries: $(Format-Code @($widest.Value.queries)).")
$lines.Add('')
$lines.Add('## Device providers')
$lines.Add('')
foreach ($kind in 'instrumentTypes', 'effectTypes') {
    $items = @($widest.Value.$kind)
    if ($items.Count -eq 0) { continue }
    $described = $items | ForEach-Object { $count = @($_.parameters).Count; "``$($_.id)`` ($count parameter$(if ($count -ne 1) { 's' }))" }
    $label = if ($kind -eq 'instrumentTypes') { 'Instruments' } else { 'Effects' }
    $lines.Add("- ${label}: $($described -join ', ')")
}
$lines.Add('- Windows x64 desktop builds add VST3 and CLAP instruments and effects discovered at run time.')
$lines.Add('')
$lines.Add('## Headless commands')
$lines.Add('')
foreach ($command in $commands) { $lines.Add("- ``kj-headless $command``") }
$lines.Add('')
$lines.Add('## MCP tools')
$lines.Add('')
$lines.Add("$($tools.Count) tools for the full desktop method table via ``services/mcp-worker``. Approval and discovery determine the available subset: $(Format-Code @($tools)).")
$lines.Add('')
$lines.Add('## Desktop actions')
$lines.Add('')
$publicCount = @($desktopTypes | Where-Object { $operationOf.ContainsKey($_) }).Count
$lines.Add("The desktop constructs $($desktopTypes.Count) command types; $publicCount map to registered operations. The [desktop action manifest](../engineering/desktop-actions.md) lists them per source file. Local commands, each a [justified exception](../specifications/05-universal-api.md#full-api-coverage-invariant): $(Format-Code @($justified.Keys)).")
$text = ($lines -join "`n") + "`n"

$manifest = [Collections.Generic.List[string]]::new()
$manifest.Add('# Desktop action manifest')
$manifest.Add('')
$manifest.Add('Generated by `tools/generate-agent-state.ps1` from `modules/ui`, `modules/api/api.cpp` and `modules/commands`. Do not edit by hand. Each desktop source file and the public operations its actions compose (API-012). Generation fails when the desktop constructs a command with no registered operation that is not a justified exception below.')
$manifest.Add('')
$manifest.Add('| Source | Operations |')
$manifest.Add('| --- | --- |')
foreach ($entry in $actions.GetEnumerator()) {
    $names = @($entry.Value | ForEach-Object { if ($operationOf.ContainsKey($_)) { $operationOf[$_] } else { "local: $_" } } | Sort-Object -Unique)
    $manifest.Add("| ``$($entry.Key)`` | $(Format-Code $names) |")
}
$manifest.Add('')
$manifest.Add('## Justified local commands')
$manifest.Add('')
$manifest.Add('| Command | Why it is not a public operation |')
$manifest.Add('| --- | --- |')
foreach ($entry in $justified.GetEnumerator()) { $manifest.Add("| ``$($entry.Key)`` | $($entry.Value) |") }
$manifestText = ($manifest -join "`n") + "`n"
$manifestPath = Join-Path $root 'docs/engineering/desktop-actions.md'

if ($Check) {
    $current = if (Test-Path -LiteralPath $Output) { (Get-Content -Raw -LiteralPath $Output) -replace "`r`n", "`n" } else { '' }
    if ($current -ne $text) {
        throw "$Output is stale. Regenerate it with: pwsh -File tools/generate-agent-state.ps1 -Headless <kj-headless>"
    }
    $currentManifest = if (Test-Path -LiteralPath $manifestPath) { (Get-Content -Raw -LiteralPath $manifestPath) -replace "`r`n", "`n" } else { '' }
    if ($currentManifest -ne $manifestText) {
        throw "$manifestPath is stale. Regenerate it with: pwsh -File tools/generate-agent-state.ps1 -Headless <kj-headless>"
    }
    Write-Output "Generated state is current."
} else {
    [IO.File]::WriteAllText($Output, $text, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText($manifestPath, $manifestText, [Text.UTF8Encoding]::new($false))
    Write-Output "Wrote $Output and $manifestPath"
}
