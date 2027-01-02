# Run the independent SDK workflows against a built kj-mcp worker and real desktop processes.
param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Configuration,
    [Parameter(Mandatory)][string]$Reports,
    [Parameter(Mandatory)][string]$Server,
    [string]$Python = 'python',
    [string[]]$Workflows = @('conformance','live','vst3','transport','pattern','timing','production',
                             'provider','assets','import','files','history','channel_rack','render_analysis','retained',
                             'phase','phase_section')
)
$ErrorActionPreference = 'Stop'
$env:KJ_MCP_SERVER = (Resolve-Path -LiteralPath $Server).Path
foreach ($name in $Workflows) {
    Write-Host "Running MCP $name"
    $desktop = "$Build/kj-desktop_artefacts/$Configuration/KJ.exe"
    if ($name -in 'provider','retained') {
        $desktop = "$Build/kj-provider-test-desktop_artefacts/$Configuration/KJ Provider Verification.exe"
    }
    $options = @("--desktop", $desktop, "--reports", "$Reports/$name")
    if ($name -in 'live','production','render_analysis') {
        $options += @('--headless', "$Build/bin/$Configuration/kj-headless.exe")
    }
    if ($name -in 'phase','phase_section') {
        $options += @('--worker', $env:KJ_MCP_SERVER)
    }
    if ($name -eq 'vst3') {
        $options += @('--effect', "$Build/kj-vst3-effect-fixture_artefacts/$Configuration/VST3/KJ ABI Effect.vst3")
        $options += @('--fixture', "$Build/kj-vst3-abi-fixture_artefacts/$Configuration/VST3/KJ ABI Instrument.vst3")
    }
    if ($name -in 'pattern','timing') {
        $folder, $file = if ($name -eq 'pattern') { 'desktop', 'pattern' } else { 'timeline', 'timeline' }
        $gui = Get-ChildItem "$Build/$folder-verification" -Recurse -Filter "$file-gui.kj" |
            Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if (!$gui) { throw "Missing $file GUI fixture" }
        $options += @('--gui', $gui.FullName)
    }
    if ($name -eq 'conformance') {
        & $Python tests/mcp/conformance.py
    } else {
        & $Python "tests/mcp/${name}_workflow.py" @options
    }
    if ($LASTEXITCODE) { throw "MCP $name failed ($LASTEXITCODE)" }
}
