param(
    [Parameter(Mandatory)][string]$Headless,
    [Parameter(Mandatory)][string]$Faults,
    [Parameter(Mandatory)][string]$Fixture,
    [Parameter(Mandatory)][string]$PatternFixture,
    [Parameter(Mandatory)][string]$Work
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$root = Join-Path $Work "storage-$([Guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path $root | Out-Null
$goldenHash = (Get-FileHash -LiteralPath $Fixture).Hash
$external = ('KJ-PROJECT 1', 'project "External" 120000 1', 'end' -join [Environment]::NewLine)

function Assert($Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function Run([string[]]$Arguments, [string]$Pattern = '', [int]$Exit = 0) {
    $result = (& $Headless @Arguments 2>&1 | Out-String)
    if ($LASTEXITCODE -ne $Exit -or $result -notmatch $Pattern) {
        throw "Unexpected exit or output for $Arguments ($LASTEXITCODE): $result"
    }
}

function Fixture([string]$Name) {
    $path = Join-Path $root "$Name.kj"
    Copy-Item -LiteralPath $baseline -Destination $path
    return $path
}

$baseline = Join-Path $root 'baseline-v3.kj'
Run @('migrate', $Fixture, $baseline)
$original = (Get-FileHash -LiteralPath $baseline).Hash
Assert ((Get-FileHash -LiteralPath $Fixture).Hash -eq $goldenHash) 'Migration modified the golden original'

function Original([string]$Path) {
    Assert ((Get-FileHash -LiteralPath $Path).Hash -eq $original) "Original changed: $Path"
}

$historyFile = Fixture 'history-rollback'
foreach ($phase in 'first', 'existing') {
    & $Faults history-rollback $historyFile history-full "$root/unused"
    Assert ($LASTEXITCODE -eq 0) "A failed checkpoint changed the $phase history"
    Original $historyFile
    Run @('checkpoint', $historyFile, 'Original') '[0-9a-f]{64}'
}

function Start-Checkpoint([string]$Mode, [string]$Path, [string]$Point) {
    $signal = Join-Path $root "signal-$([Guid]::NewGuid().ToString('N'))"
    $child = Start-Process -FilePath $Faults -ArgumentList ('{0} "{1}" {2} "{3}"' -f $Mode, $Path, $Point, $signal) -WindowStyle Hidden -PassThru -RedirectStandardError "$signal.stderr" -RedirectStandardOutput "$signal.stdout"
    try {
        $deadline = [DateTime]::UtcNow.AddSeconds(8)
        do {
            $child.Refresh()
            if ($child.HasExited) { throw "Child exited at $($Point): $(Get-Content -Raw -LiteralPath "$signal.stderr")" }
            if ((Test-Path -LiteralPath $signal) -and (Get-Content -Raw -LiteralPath $signal) -eq $Point) {
                return @{ Process = $child; Signal = $signal }
            }
            Start-Sleep -Milliseconds 20
        } while ([DateTime]::UtcNow -lt $deadline)
        throw "Child did not reach $Point"
    } catch {
        if (!$child.HasExited) { $child.Kill(); $child.WaitForExit() }
        throw
    }
}

function Interrupt([string]$Mode, [string]$Path, [string]$Point) {
    $child = (Start-Checkpoint $Mode $Path $Point).Process
    $child.Kill()
    $child.WaitForExit()
    Assert ($child.ExitCode -ne 0) "Child exited normally at $Point"
}

foreach ($point in 'before-payload', 'partial-payload', 'payload-written', 'payload-validated', 'payload-flushed') {
    $path = Fixture $point
    Interrupt save $path $point
    Original $path
    Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=yes'
    Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=no'
    Run @('validate', $path) '^valid'
    Original $path
}

foreach ($point in 'ready', 'before-publication') {
    $path = Fixture $point
    Interrupt save $path $point
    Original $path
    Run @('recover', $path, 'status') 'saved=yes candidate=yes interrupted=yes'
    Interrupt recover $path 'recovery-started'
    Interrupt recover $path 'before-publication'
    Run @('recover', $path, 'status') 'saved=yes candidate=yes interrupted=yes'
    Original $path
    Run @('recover', $path, 'publish')
    Run @('inspect', $path) '(?s)project "Newer" 2 1 5 -300.*tempo 3 3840 158125.*meter 4 3840 6 8.*track 1 "Recoverable Synth" 0 500 0 0 "kj\.poly-synth" 1 7 0.*parameter waveform i:2'
    Run @('recover', $path, 'publish') 'No validated candidate' 1
}

foreach ($point in 'after-publication', 'publication-confirmed', 'confirmation-cleanup') {
    $path = Fixture $point
    Interrupt save $path $point
    Run @('inspect', $path) '(?s)project "Newer" 2 1 5 -300.*tempo 3 3840 158125.*meter 4 3840 6 8.*track 1 "Recoverable Synth" 0 500 0 0 "kj\.poly-synth" 1 7 0.*parameter waveform i:2'
    Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=no'
    Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=no'
}

$path = Join-Path $root 'first-save.kj'
Interrupt save $path 'ready'
Assert (!(Test-Path -LiteralPath $path)) 'An interrupted first save unexpectedly published the target'
Run @('recover', $path, 'status') 'saved=no candidate=yes interrupted=yes'
Run @('recover', $path, 'publish')
Run @('inspect', $path) '(?s)project "Newer" 2 1 5 -300.*tempo 3 3840 158125.*meter 4 3840 6 8.*track 1 "Recoverable Synth" 0 500 0 0 "kj\.poly-synth" 1 7 0.*parameter waveform i:2'

$path = Fixture 'preserve-both'
Interrupt save $path 'ready'
$copy = Join-Path $root 'recovered-copy.kj'
Run @('recover', $path, 'copy', $copy)
Run @('recover', $path, 'copy', $copy) 'Choose a new file' 1
Run @('inspect', $copy) '(?s)project "Newer" 2 1 5 -300.*tempo 3 3840 158125.*meter 4 3840 6 8.*track 1 "Recoverable Synth" 0 500 0 0 "kj\.poly-synth" 1 7 0.*parameter waveform i:2'
Original $path
Interrupt discard $path 'recovery-discard'
Run @('recover', $path, 'status') 'saved=yes candidate=no'
Original $path

$path = Fixture 'writer-conflict'
$child = (Start-Checkpoint hold $path held).Process
try {
    Run @('new', $path, 'Conflicting', '--overwrite') 'conflict: Another process' 1
    $alias = Join-Path $root 'WRITER-CONFLICT.KJ'
    Run @('new', $alias, 'Conflicting', '--overwrite') 'conflict: Another process' 1
    Run @('recover', $path, 'status') 'conflict: Another process' 1
    Run @('inspect', $path) 'Evening Study'
} finally {
    $child.Kill()
    $child.WaitForExit()
}
Original $path
Run @('new', $path, 'Writer released', '--overwrite')
Run @('inspect', $path) 'Writer released'

$path = Fixture 'read-only-target'
[IO.File]::SetAttributes($path, [IO.FileAttributes]::ReadOnly)
try {
    Run @('new', $path, 'Denied', '--overwrite') 'Save failed. The previous state and recovery candidate were kept' 1
    Original $path
    Run @('recover', $path, 'status') 'saved=yes candidate=yes'
} finally {
    [IO.File]::SetAttributes($path, [IO.FileAttributes]::Normal)
}
Run @('recover', $path, 'keep-saved')
Original $path

$path = Fixture 'hard-linked-project'
$alias = Join-Path $root 'hard-link.kj'
New-Item -ItemType HardLink -Path $alias -Target $path | Out-Null
Run @('new', $alias, 'Denied', '--overwrite') 'Publication requires a regular file with one name' 1
Run @('inspect', $alias) 'Evening Study'
Original $path

$path = Fixture 'workspace-failure'
$signal = Join-Path $root 'unused'
$result = (& $Faults dirty $path storage-full $signal | Out-String)
Assert ($LASTEXITCODE -eq 0 -and $result -match 'Workspace edits retained') 'Storage failure cleared the dirty workspace'
Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=yes'
Original $path

$path = Fixture 'workspace-uncertain'
$result = (& $Faults dirty $path confirmation-error $signal | Out-String)
Assert ($LASTEXITCODE -eq 0 -and $result -match 'Workspace edits retained') 'Uncertain save cleared the dirty workspace'
Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=no'
Run @('inspect', $path) 'track .* "Unsaved"'

$path = Fixture 'external-edit'
$checkpoint = Start-Checkpoint dirty $path 'dirty-ready'
try {
    [IO.File]::WriteAllText($path, $external)
    New-Item -ItemType File -Path "$($checkpoint.Signal).resume" | Out-Null
    Assert ($checkpoint.Process.WaitForExit(5000)) 'External edit test did not finish'
    Assert ($checkpoint.Process.ExitCode -eq 0) 'External edit did not preserve the unsaved workspace'
    Run @('inspect', $path) 'project "External"'
} finally {
    if (!$checkpoint.Process.HasExited) { $checkpoint.Process.Kill(); $checkpoint.Process.WaitForExit() }
}

$path = Fixture 'changed-base'
Interrupt save $path 'ready'
[IO.File]::WriteAllText($path, $external)
Run @('recover', $path, 'publish') 'Recovery files disagree' 1
Run @('inspect', $path) 'project "External"'

foreach ($kind in 'intent', 'ready', 'candidate', 'unexpected') {
    $path = Fixture "bad-$kind"
    Interrupt save $path 'ready'
    $file = Join-Path "$path.kj-recovery" $kind
    [IO.File]::WriteAllText($file, 'invalid')
    Run @('recover', $path, 'publish') '(format|version):' 1
    Original $path
    Assert (Test-Path -LiteralPath $file) "Evidence was removed: $file"
}

$path = Fixture 'foreign-metadata'
$foreign = Fixture 'other-project'
Interrupt save $path 'ready'
Interrupt save $foreign 'ready'
Copy-Item -Force -LiteralPath "$foreign.kj-recovery/intent" -Destination "$path.kj-recovery/intent"
Copy-Item -Force -LiteralPath "$foreign.kj-recovery/ready" -Destination "$path.kj-recovery/ready"
Run @('recover', $path, 'publish') 'Recovery files disagree' 1
Original $path

$path = Join-Path $root 'newer-format.kj'
[IO.File]::WriteAllText($path, ('KJ-PROJECT 99', 'future' -join [Environment]::NewLine))
$newer = (Get-FileHash -LiteralPath $path).Hash
Run @('new', $path, 'Downgrade', '--overwrite') 'version: Unsupported project format' 1
Assert ((Get-FileHash -LiteralPath $path).Hash -eq $newer) 'Newer format was overwritten'
foreach ($invalid in @{
    'truncated' = ('KJ-PROJECT 1', 'project "Bad" 120000 1' -join [Environment]::NewLine)
    'invalid-id' = ('KJ-PROJECT 1', 'project "Bad" 120000 1', 'track 0 "Invalid"', 'end' -join [Environment]::NewLine)
}.GetEnumerator()) {
    $path = Join-Path $root "$($invalid.Key).kj"
    [IO.File]::WriteAllText($path, $invalid.Value)
    Run @('validate', $path) '(format|invalid):' 1
}
Run @('inspect', $Fixture) '(?s)project "Evening Study" 17 3 3.*tempo 1 0 108000'

$audio = Join-Path $root 'asset-input.wav'
[IO.File]::WriteAllBytes($audio, [Convert]::FromHexString(
    '524946462800000057415645666D74201000000001000100401F0000803E000002001000646174610400000000800040'))
$digest = (Get-FileHash -LiteralPath $audio).Hash.ToLowerInvariant()
$path = Fixture 'asset-before-publish'
Interrupt asset-save $path 'asset-staged'
Original $path
Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=no'
Assert (!(Test-Path -LiteralPath "$path.kj-assets/$digest")) 'Partial audio was published'

$path = Fixture 'asset-after-publish'
Interrupt asset-save $path 'asset-published'
Original $path
Run @('recover', $path, 'status') 'saved=yes candidate=no interrupted=no'
Assert ((Get-FileHash -LiteralPath "$path.kj-assets/$digest").Hash.ToLowerInvariant() -eq $digest) 'Published object changed'

$path = Join-Path $root 'asset-first-save.kj'
Interrupt asset-save $path 'ready'
Assert (!(Test-Path -LiteralPath $path)) 'First asset save published the project early'
$object = "$path.kj-assets/$digest"
Remove-Item -LiteralPath $object
Run @('recover', $path, 'publish') 'missing:' 1
Run @('restore-audio', $path, '1', $audio)
Remove-Item -LiteralPath $audio
Run @('recover', $path, 'publish')
Run @('list-assets', $path) '"availability":"available"'
$copy = Join-Path $root 'asset-copy.kj'
Run @('migrate', $path, $copy)
Assert ((Get-FileHash -LiteralPath "$copy.kj-assets/$digest").Hash.ToLowerInvariant() -eq $digest) 'Save As lost the object'
Run @('list-assets', $copy) '"availability":"available"'
New-Item -ItemType HardLink -Path $audio -Target $object | Out-Null
Run @('import-audio', $copy, $audio, 'Alias') 'regular file with one name' 1
Remove-Item -LiteralPath $audio
Run @('import-audio', $copy, (Join-Path $root './asset-input.wav'), 'Traversal') 'unsupported path component' 1

$path = Join-Path $root 'pattern-recovery.kj'
Run @('migrate', $PatternFixture, $path)
$before = (& $Headless inspect $path | Out-String)
Assert ($LASTEXITCODE -eq 0 -and $before -match 'pattern-placement') 'The pattern fixture did not reopen'
Interrupt pattern-save $path 'ready'
Run @('recover', $path, 'status') 'saved=yes candidate=yes interrupted=yes'
Run @('recover', $path, 'publish')
$after = (& $Headless inspect $path | Out-String)
Assert ($LASTEXITCODE -eq 0 -and $after -ceq $before.Replace('"Main Signal"', '"Recovered Signal"')) 'Pattern recovery changed relationships, allocators or assets'
Run @('list-assets', $path) '"availability":"available"'
Write-Output "Process recovery verified in $root"
