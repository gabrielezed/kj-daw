#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Executable,
    [Parameter(Mandatory)][string]$Headless,
    [Parameter(Mandatory)][string]$ReportDirectory
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/kj-live.ps1"
$run = Join-Path ([IO.Path]::GetFullPath($ReportDirectory)) ('run-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $run | Out-Null
$exe = (Get-Item -LiteralPath $Executable).FullName
$desktop = Start-Process $exe -ArgumentList ('--verify-live "' + $run + '"') -PassThru -WindowStyle Hidden
$endpoint = "kj-live-v1-$($desktop.Id)"
$clientLog = Join-Path $run 'client.txt'
$log = Join-Path $run 'desktop-live.txt'

function Assert-Kj([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}
function Wait-KjFile([string]$Name) {
    $path = Join-Path $run $Name
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    while (!(Test-Path -LiteralPath $path)) {
        if ($desktop.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw "Desktop checkpoint failed ($Name)." }
        Start-Sleep -Milliseconds 20
    }
}
function Step-Kj([string]$Name) {
    [IO.File]::WriteAllText((Join-Path $run "$Name.request"), '')
    Wait-KjFile "$Name.done"
}
function Denied-Kj($Response, [string]$Code) {
    Assert-Kj (!$Response.ok -and $Response.error.code -ceq $Code) "Expected $Code, received $($Response.error.code)."
}
function Open-KjRaw {
    $pipe = [IO.Pipes.NamedPipeClientStream]::new(
        '.', $endpoint, [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous)
    try { $pipe.Connect(3000); $pipe } catch { $pipe.Dispose(); throw }
}
function Send-KjRawFrame($Pipe, [string]$Frame) {
    $bytes = [Text.Encoding]::UTF8.GetBytes($Frame)
    $header = [BitConverter]::GetBytes([uint32]$bytes.Length)
    $Pipe.Write($header, 0, $header.Length)
    $Pipe.Write($bytes, 0, $bytes.Length)
}
function Describe-Kj($Grant) {
    $response = Invoke-KjLive @Grant -Method 'session.describe'
    Assert-Kj $response.ok "Describe failed ($($response.error.code))."
    $response.result
}
function Notes-Kj($Grant, $Revision, $Clip) {
    $response = Invoke-KjLive @Grant -Method 'midi.notes.list' -Fields "$Revision $Clip 0 128"
    Assert-Kj $response.ok "Note query failed ($($response.error.code))."
    $response.result.items
}
function Wait-KjScript($Grant, $Started) {
    Assert-Kj $Started.ok "The script did not start ($($Started.error.code): $($Started.error.message))."
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    do {
        $status = Invoke-KjLive @Grant -Method 'script.status' -Fields $Started.result.runId
        Assert-Kj ($status.ok -and [DateTime]::UtcNow -lt $deadline) 'A script did not end.'
        if ($status.result.state -ne 'running') { return $status.result }
        Start-Sleep -Milliseconds 20
    } while ($true)
}
function Commit-Kj($Grant, $Revision, $Id, $Commands) {
    Invoke-KjLive @Grant -Method 'transaction.commit' -Id $Id -Fields $Revision -Commands $Commands
}

$jobs = @()
try {
    Wait-KjFile 'ready'
    Assert-Kj ($endpoint -cin @(Get-KjLiveEndpoint)) 'Desktop endpoint is absent from discovery.'
    $idle = Open-KjRaw
    try {
        $acl = [IO.Pipes.PipesAclExtensions]::GetAccessControl($idle)
        $rules = @($acl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier]))
        $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User
        Assert-Kj ($acl.AreAccessRulesProtected -and $rules.Length -eq 1 -and $rules[0].IdentityReference -eq $sid -and
            $rules[0].AccessControlType -eq 'Allow') 'The endpoint DACL is not restricted to the current user.'
        # Connect while the first client holds an incomplete frame.
        Assert-Kj (Invoke-KjLive $endpoint 'session.hello').ok 'Slow client held the endpoint past its read deadline.'
    } finally { $idle.Dispose() }
    $broken = Open-KjRaw
    $broken.WriteByte(5)
    $broken.Dispose()
    $hello = Invoke-KjLive $endpoint 'session.hello'
    Assert-Kj ($hello.ok -and $hello.result.protocol -eq 1) 'Discovery failed after incomplete disconnect.'
    $sessionId = $hello.result.session
    Denied-Kj (Invoke-KjLive $endpoint 'session.describe' -Session $sessionId) 'unauthorized'
    Denied-Kj (Invoke-KjLive $endpoint 'session.describe' -Session $sessionId -Ticket ('f' * 64)) 'unauthorized'
    Denied-Kj (Invoke-KjLiveFrame $endpoint 'KJ-LIVE 99 1 session.hello - -') 'version'
    Denied-Kj (Invoke-KjLiveFrame $endpoint 'KJ-LIVE 1 1 example.missing - -') 'method'
    Denied-Kj (Invoke-KjLiveFrame $endpoint 'KJ-LIVE 1 bad session.hello - -') 'format'
    Denied-Kj (Invoke-KjLiveFrame $endpoint ('x' * 140000)) 'limit'
    Denied-Kj (Invoke-KjLiveFrame $endpoint ("KJ-LIVE 1 1 session.hello - -`n" + 'x' * 72000)) 'limit'

    $withdrawn = Request-KjLiveAccess $endpoint 'KJ verification withdrawn request'
    Assert-Kj (Invoke-KjLive @withdrawn -Method 'session.disconnect').ok 'A pending request could not be withdrawn.'
    Denied-Kj (Invoke-KjLive @withdrawn -Method 'session.describe') 'unauthorized'
    $read = Request-KjLiveAccess $endpoint 'KJ verification reader'
    Denied-Kj (Invoke-KjLive @read -Method 'session.describe') 'pending'
    Step-Kj 'read'
    $initial = Describe-Kj $read
    Assert-Kj ($initial.dirty -and $initial.trackCount -eq 2 -and $initial.revision -eq '1') 'Unsaved GUI track is absent.'
    Denied-Kj (Commit-Kj $read $initial.revision 1 @('project.set-tempo 123000')) 'permission'
    $writeA = Request-KjLiveAccess $endpoint 'KJ verification editor A'
    Step-Kj 'write-a'
    $writeB = Request-KjLiveAccess $endpoint 'KJ verification editor B'
    Step-Kj 'write-b'
    $legacySchema = (Invoke-KjLive @writeA -Method 'api.discover').result
    Assert-Kj ($legacySchema.live.methodSchemaVersion -eq 1 -and $legacySchema.live.methods.Count -gt 0) 'Missing method schema.'
    foreach ($property in $legacySchema.live.PSObject.Properties) {
        if ($property.Name -like '*Version') {
            Assert-Kj ($hello.result.($property.Name) -eq $property.Value) "Version missing from hello: $($property.Name)"
        }
    }
    foreach ($method in $legacySchema.live.methods) {
        Assert-Kj ($method.fields -is [array] -and
            [bool]$method.parameters -eq ($method.fields.Count -gt 0)) "Missing fields for $($method.name)"
        foreach ($field in $method.fields) {
            Assert-Kj ($field.name -and $field.type -and $field.optional -is [bool]) "Incomplete field on $($method.name)"
            $signature = if ($method.name -eq 'assets.import-files') { 'KJ-IMPORT 1' } else { 'KJ-EDIT 1' }
            if ($field.type -eq 'batch') { Assert-Kj ($field.follows -ceq $signature) "Missing batch framing on $($method.name)." }
        }
    }
    $invoke = $legacySchema.live.methods | Where-Object name -eq 'history.invoke'
    $history = (Invoke-KjLive @writeA -Method 'history.discover').result
    Assert-Kj ($invoke.fields[-1].variants.Count -eq $history.operations.Count) 'Missing history variants.'
    $liveSchema = (Invoke-KjLive @writeA -Method 'api.discover-timing').result
    $offlineSchema = & $Headless discover | ConvertFrom-Json
    Assert-Kj ($LASTEXITCODE -eq 0 -and $liveSchema.commands.Count -eq 37 -and
        ($liveSchema.commands | ConvertTo-Json -Depth 12 -Compress) -ceq
        ($offlineSchema.commands | ConvertTo-Json -Depth 12 -Compress)) 'Live and headless registries differ.'
    $legacyCommands = @($offlineSchema.commands | Where-Object name -NotMatch '^(tempo|meter)\.')
    Assert-Kj ($legacySchema.live.timingVersion -eq 1 -and $legacySchema.commands.Count -eq 29 -and
        ($legacySchema.commands | ConvertTo-Json -Depth 12 -Compress) -ceq
        ($legacyCommands | ConvertTo-Json -Depth 12 -Compress)) 'Legacy negotiation changed the 29-operation registry.'
    $trackPage = (Invoke-KjLive @read -Method 'tracks.list' -Fields "$($initial.revision) 0 1").result
    Assert-Kj ($trackPage.total -eq 2 -and $trackPage.nextOffset -eq 1) 'Track pagination disagrees with active session.'
    $trackId = $trackPage.items[0].id
    $clip = (Invoke-KjLive @read -Method 'clips.list' -Fields "$($initial.revision) $trackId 0 128").result.items[0]
    $tone = @(Notes-Kj $read $initial.revision $clip.id)[0]
    Assert-Kj ($tone.id -eq '3' -and $tone.pitch -eq 69 -and $tone.velocity -eq 100) 'MIDI note fields differ from the fixture.'

    Step-Kj 'gui-change'
    Denied-Kj (Commit-Kj $writeA $initial.revision 1 @('project.set-tempo 123000')) 'conflict'
    $revision = (Describe-Kj $writeA).revision
    Denied-Kj (Commit-Kj $writeA $revision 2 @('project.set-tempo 123000','midi.remove-note 9999')) 'missing'
    Denied-Kj (Commit-Kj $writeA $revision 2 @('project.set-tempo 124000')) 'duplicate_request'
    $tooMany = @('project.set-tempo 120000') * 65
    Denied-Kj (Invoke-KjLive @writeA -Method 'transaction.preview' -Fields $revision -Commands $tooMany) 'limit'
    $same = Commit-Kj $writeA $revision 3 @('project.set-tempo 120000')
    Assert-Kj ($same.ok -and !$same.result.changed -and $same.result.revision -eq $revision) 'No-op advanced the revision.'

    # Derive a velocity and pitch transformation from the observed note.
    $transformed = "midi.edit-note $($tone.id) $($tone.start) $($tone.duration) $($tone.pitch + 3) $([int]($tone.velocity / 4))"
    $preview = Invoke-KjLive @writeA -Method 'transaction.preview' -Fields $revision -Commands $transformed
    Assert-Kj ($preview.ok -and $preview.result.changed -and $preview.result.revision -eq $revision -and
        @(Notes-Kj $read $revision $clip.id)[0].velocity -eq 100) 'Preview published musical state.'
    Step-Kj 'gesture'
    $edited = Commit-Kj $writeA $revision 4 @($transformed)
    Assert-Kj ($edited.ok -and $edited.result.changed) 'External transformation did not commit.'
    $replayed = Commit-Kj $writeA $revision 4 @($transformed)
    Assert-Kj ($replayed.ok -and $edited.result.revision -eq $replayed.result.revision) 'Retry did not return the same receipt.'
    Step-Kj 'observe'
    $liveNote = @(Notes-Kj $read $edited.result.revision $clip.id)[0]
    Assert-Kj ($liveNote.velocity -eq 25 -and $liveNote.pitch -eq 72) 'Client could not read the edited note.'
    Denied-Kj (Invoke-KjLive @read -Method 'midi.notes.list' -Fields "$revision $($clip.id) 0 128") 'conflict'
    Step-Kj 'undo'
    Assert-Kj (@(Notes-Kj $read (Describe-Kj $read).revision $clip.id)[0].velocity -eq 100) 'Client did not observe GUI undo.'
    Step-Kj 'redo'
    Assert-Kj (@(Notes-Kj $read (Describe-Kj $read).revision $clip.id)[0].velocity -eq 25) 'Client did not observe GUI redo.'

    $revision = (Describe-Kj $writeA).revision
    foreach ($writer in @(@{ Grant = $writeA; Id = 5; Tempo = 125000 }, @{ Grant = $writeB; Id = 1; Tempo = 126000 })) {
        $jobs += Start-ThreadJob -ArgumentList "$PSScriptRoot/kj-live.ps1",$writer,$revision -ScriptBlock {
            param($Client, $Writer, $Revision)
            . $Client
            $grant = $Writer.Grant
            Invoke-KjLive @grant -Method 'transaction.commit' -Id $Writer.Id -Fields $Revision -Commands "project.set-tempo $($Writer.Tempo)"
        }
    }
    $null = Wait-Job -Job $jobs -Timeout 8
    $results = @(Receive-Job -Job $jobs)
    Assert-Kj ($results.Count -eq 2 -and @($results | Where-Object ok).Count -eq 1 -and
        @($results | Where-Object { $_.error.code -eq 'conflict' }).Count -eq 1) 'Competing writes did not yield one conflict.'
    $current = Describe-Kj $writeB
    $undo = Invoke-KjLive @writeB -Method 'history.undo' -Id 2 -Fields $current.revision
    Assert-Kj ($undo.ok -and (Describe-Kj $read).milliBpm -eq 120000) 'External undo did not restore the shared tempo.'
    $redo = Invoke-KjLive @writeB -Method 'history.redo' -Id 3 -Fields $undo.result.revision
    Assert-Kj ($redo.ok -and (Describe-Kj $read).milliBpm -eq $current.milliBpm) 'External redo did not restore the shared tempo.'
    Step-Kj 'resume'
    $revision = (Describe-Kj $writeA).revision
    $removed = Commit-Kj $writeA $revision 6 @("midi.remove-note $($tone.id)")
    Assert-Kj $removed.ok 'Could not remove the note during playback.'
    Step-Kj 'silence'
    $inserted = Commit-Kj $writeA $removed.result.revision 7 @("midi.add-note $($clip.id) 0 $($tone.duration) $($tone.pitch) 100")
    Assert-Kj ($inserted.ok -and $inserted.result.created.Count -eq 1 -and $inserted.result.created[0] -ne $tone.id) 'The inserted note lacked a fresh ID.'
    Step-Kj 'insert'
    $moved = Commit-Kj $writeA $inserted.result.revision 8 @("clips.move $($clip.id) $trackId 960")
    Assert-Kj $moved.ok 'Could not move the clip through IPC.'
    Step-Kj 'clip-edit'
    $ui = (Invoke-KjLive @read -Method 'ui.selection.get').result
    Assert-Kj ($ui.clipId -eq $clip.id) 'The moved clip is absent from the selection query.'

    [IO.File]::WriteAllText((Join-Path $run 'cancel.request'), '')
    Wait-KjFile 'cancel.ready'
    $abandoned = Open-KjRaw
    try {
        Send-KjRawFrame $abandoned ("KJ-LIVE 1 9 transaction.commit $sessionId $($writeA.Ticket) $($moved.result.revision)" +
            [char]10 + 'KJ-EDIT 1' + [char]10 + 'project.set-tempo 140000')
    } finally { $abandoned.Dispose() }
    [IO.File]::WriteAllText((Join-Path $run 'cancel.release'), '')
    Wait-KjFile 'cancel.done'
    Assert-Kj ((Describe-Kj $writeA).revision -eq $moved.result.revision) 'An abandoned request mutated the project.'

    # SCRIPT-001: preview, one commit, one active run, limits of the grant and Stop.
    $song = "for i = 1, 3 do kj.tracks.add{ name = kj.args.name .. i } end`nreturn { selected = kj.query.selection().clipId, tracks = #kj.query.tracks() }"
    $endless = "kj.progress(0.5, 'Turning')`nwhile true do end"
    $before = Describe-Kj $writeA
    Denied-Kj (Invoke-KjScript @read -Id 20 -Base $before.revision -Source $song) 'permission'
    Denied-Kj (Invoke-KjScript @writeA -Id 20 -Base '0' -Source $song) 'conflict'
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $preview = Wait-KjScript $writeA (Invoke-KjScript @writeA -Id 21 -Base $before.revision -Source $song -Json '{"name":"Città "}' -Step 'Three tracks')
    $scriptMilliseconds = $clock.ElapsedMilliseconds
    Assert-Kj ($preview.state -eq 'finished' -and $preview.result.tracks -eq $before.trackCount + 3 -and $preview.result.selected -eq $clip.id -and
        $preview.created.track.Count -eq 3 -and (Describe-Kj $writeA).revision -eq $before.revision) "Unexpected script preview ($($preview.error.message))."
    Denied-Kj (Invoke-KjLive @writeB -Method 'script.status' -Fields $preview.runId) 'missing'
    $committed = Invoke-KjLive @writeA -Method 'script.commit' -Id 22 -Fields $preview.runId
    $after = Describe-Kj $writeA
    Assert-Kj ($committed.ok -and $committed.result.state -eq 'committed' -and $committed.result.revision -eq $after.revision -and
        $after.trackCount -eq $before.trackCount + 3 -and $after.undoStep -ceq 'Three tracks') 'The previewed script was not committed as one named step.'
    $undone = Invoke-KjLive @writeA -Method 'history.undo' -Id 23 -Fields $after.revision
    Assert-Kj ($undone.ok -and (Describe-Kj $writeA).trackCount -eq $before.trackCount) 'One undo did not remove the script.'

    $running = Invoke-KjScript @writeB -Id 20 -Base $undone.result.revision -Source $endless -Step 'Endless'
    Assert-Kj ($running.ok -and $running.result.state -eq 'running') 'The script did not start.'
    $busy = Invoke-KjScript @writeA -Id 24 -Base $undone.result.revision -Source $song
    Denied-Kj $busy 'busy'
    Assert-Kj ($busy.error.details.step -ceq 'Endless') 'Busy did not name the active script.'
    Step-Kj 'script-stop'
    Assert-Kj ((Wait-KjScript $writeB $running).state -eq 'cancelled') 'Stop did not cancel the script.'

    # Ending the grant stops its script. An edit during a run makes the commit fail.
    Assert-Kj (Invoke-KjScript @read -Id 21 -Base $undone.result.revision -Source $endless -Mode 'read').ok 'A read-only script did not start.'
    Assert-Kj (Invoke-KjLive @read -Method 'session.disconnect').ok 'Client disconnect failed.'
    $slow = Invoke-KjScript @writeA -Id 25 -Base $undone.result.revision -Source "for i = 1, 3e7 do end`nkj.tracks.add{ name = 'Late' }" -Mode 'commit'
    Assert-Kj $slow.ok "The script of a closed grant still ran ($($slow.error.code))."
    Assert-Kj (Commit-Kj $writeB $undone.result.revision 21 @('project.set-tempo 131000')).ok 'An edit during a script was refused.'
    $slow = Wait-KjScript $writeA $slow
    Assert-Kj ($slow.state -eq 'failed' -and $slow.error.code -eq 'conflict' -and
        (Describe-Kj $writeA).trackCount -eq $before.trackCount) 'A script overwrote a newer edit.'
    Denied-Kj (Invoke-KjLive @read -Method 'session.describe') 'unauthorized'
    Step-Kj 'replace'
    Denied-Kj (Commit-Kj $writeA '0' 10 @('midi.remove-note 3')) 'session'
    $replacement = Request-KjLiveAccess $endpoint 'KJ verification replacement reader'
    Step-Kj 'read-again'
    Assert-Kj (@(Notes-Kj $replacement '0' $clip.id)[0].velocity -eq 25) 'Reloaded note does not match the saved edit.'
    Step-Kj 'revoke'
    Denied-Kj (Invoke-KjLive @replacement -Method 'session.describe') 'unauthorized'
    $expiring = Request-KjLiveAccess $endpoint 'KJ verification expiring reader'
    Step-Kj 'expiring'
    Assert-Kj ((Describe-Kj $expiring).revision -eq '0') 'The grant was denied before expiry.'
    Step-Kj 'expire-grant'
    Denied-Kj (Invoke-KjLive @expiring -Method 'session.describe') 'unauthorized'
    $pending = Request-KjLiveAccess $endpoint 'KJ verification expiring pairing'
    Step-Kj 'expire-pairing'
    Denied-Kj (Invoke-KjLive @pending -Method 'session.describe') 'unauthorized'

    $last = Request-KjLiveAccess $endpoint 'KJ verification closing writer'
    Step-Kj 'final-write'
    [IO.File]::WriteAllText((Join-Path $run 'shutdown.request'), '')
    Wait-KjFile 'shutdown.ready'
    $idle = Open-KjRaw
    try {
        Send-KjRawFrame $idle ("KJ-LIVE 1 1 transaction.commit $($last.Session) $($last.Ticket) 0" +
            [char]10 + 'KJ-EDIT 1' + [char]10 + 'project.set-tempo 140000')
        [IO.File]::WriteAllText((Join-Path $run 'shutdown.release'), '')
        Wait-KjFile 'shutdown.done'
        Assert-Kj ($idle.ReadByte() -eq -1) 'Pending client did not disconnect on shutdown.'
    } finally { $idle.Dispose() }
    Assert-Kj ($desktop.WaitForExit(5000) -and $desktop.ExitCode -eq 0) 'Desktop verification returned a failure.'
    Assert-Kj ($endpoint -cnotin @(Get-KjLiveEndpoint)) 'Endpoint still exists after shutdown.'
    'PASS: two processes, current-user DACL, approval gating, registry, pagination, replay, invalid and stale requests, preview, live edits, shared history, save/reopen, competing clients, expiry, revocation, queued cancellation, scripts and I/O shutdown.',
        "Script of three tracks, from call to report: $scriptMilliseconds ms." |
        Set-Content -LiteralPath $clientLog
    Get-Content -LiteralPath $clientLog,$log
} catch {
    "FAIL: $($_.Exception.Message)" | Set-Content -LiteralPath $clientLog
    if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log }
    throw
} finally {
    if (!$desktop.HasExited) { Stop-Process -Id $desktop.Id; $null = $desktop.WaitForExit(5000) }
    if ($jobs.Count) { Remove-Job -Job $jobs -Force }
}
