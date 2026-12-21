# Add the kj-mcp worker, its agent skill and the licenses of the modules linked into it to a KJ package folder.
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$Go = 'go'
)
$ErrorActionPreference = 'Stop'
$source = Join-Path $PSScriptRoot '../services/mcp-worker'
$Out = (New-Item -ItemType Directory -Force $Out).FullName
$worker = Join-Path $Out 'kj-mcp.exe'
$saved = $env:CGO_ENABLED, $env:GOOS, $env:GOARCH

function Copy-License([string]$From, [string]$Name) {
    if (!(Test-Path -LiteralPath "$From/LICENSE")) { throw "Missing license for $Name" }
    $to = New-Item -ItemType Directory -Force "$Out/licenses/kj-mcp/$Name"
    Get-ChildItem -LiteralPath $From -File | Where-Object Name -Match '^(LICENSE|NOTICE|PATENTS)' |
        Copy-Item -Destination $to -Force
}

Push-Location $source
try {
    $env:CGO_ENABLED, $env:GOOS, $env:GOARCH = '0', 'windows', 'amd64'
    & $Go build -trimpath -o $worker ./cmd/kj-mcp
    if ($LASTEXITCODE -ne 0) { throw 'The kj-mcp build failed' }
    # The binary lists exactly the modules linked into it; go.sum also names test-only ones.
    $modules = & $Go version -m $worker | ForEach-Object { if ($_ -match '^\s+dep\s+(\S+)\s') { $Matches[1] } }
    if ($LASTEXITCODE -ne 0 -or !$modules) { throw 'The kj-mcp module list is unreadable' }
    foreach ($module in $modules) {
        $folder = & $Go list -m -f '{{.Dir}}' $module
        if ($LASTEXITCODE -ne 0) { throw "Cannot locate $module" }
        Copy-License $folder $module
    }
    Copy-License (& $Go env GOROOT) 'go'
} finally {
    Pop-Location
    $env:CGO_ENABLED, $env:GOOS, $env:GOARCH = $saved
}
Get-FileHash $worker -Algorithm SHA256 | ForEach-Object Hash | Set-Content "$worker.sha256"
New-Item -ItemType Directory -Force "$Out/skills" | Out-Null
Copy-Item -Recurse -Force "$source/skills/kj-daw" "$Out/skills/"
