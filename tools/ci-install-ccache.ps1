#requires -Version 7.0
# Installs the ccache release named by CCACHE_VERSION on a GitHub-hosted runner and puts it on PATH for later steps.
$ErrorActionPreference = 'Stop'
if ($IsLinux) {
    sudo apt-get install -y --no-install-recommends ccache
    if ($LASTEXITCODE -ne 0) {
        sudo apt-get update
        sudo apt-get install -y --no-install-recommends ccache
        if ($LASTEXITCODE -ne 0) { throw 'Cannot install ccache.' }
    }
} elseif ($IsWindows) {
    $name = "ccache-$env:CCACHE_VERSION-windows-x86_64"
    $archive = Join-Path $env:RUNNER_TEMP "$name.zip"
    Invoke-WebRequest "https://github.com/ccache/ccache/releases/download/v$env:CCACHE_VERSION/$name.zip" -OutFile $archive
    $digest = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash
    if ($digest -ne $env:CCACHE_WINDOWS_SHA256) { throw "Unexpected ccache archive digest $digest." }
    Expand-Archive -LiteralPath $archive -DestinationPath $env:RUNNER_TEMP -Force
    Join-Path $env:RUNNER_TEMP $name | Add-Content -LiteralPath $env:GITHUB_PATH
} else {
    throw 'Unsupported runner platform.'
}
