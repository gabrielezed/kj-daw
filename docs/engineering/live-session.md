# Control the open Windows session

For playback and device status, use the separate [runtime scopes and methods](live-transport.md).

[ADR-008](../decisions/0008-authorized-local-session-access.md) describes the shared control boundary. The [protocol reference](live-protocol.md) specifies how independent clients connect. [Windows verification](../verification/windows-live-session.md) records the artifact and checks.

Start KJ and open a copy of a project, for example `tests/fixtures/evening-desktop.kj`. Add a MIDI track or change a note in the GUI without saving, then choose **Session → Enable Local Access**. Keep the same PowerShell 7 process open for the entire workflow. The following reference client uses no stored credentials.

```powershell
. ./tools/kj-live.ps1
Get-KjLiveEndpoint
$endpoint = Get-KjLiveEndpoint | Select-Object -First 1   # Choose the intended PID if several are listed.
$kj = Request-KjLiveAccess -Endpoint $endpoint -Label 'Velocity study'
```

In KJ choose **Session → Review Connection Request → Read and Edit**. Use **Read Only** if you only want queries. **Allow All in This Session** also grants every permission and stops later confirmations, until the project closes or this shell exits. Verify that the name and PID are the ones you expected. Run this in the same shell after approval:

```powershell
$description = (Invoke-KjLive @kj -Method session.describe).result
$revision = $description.revision
$description
(Invoke-KjLive @kj -Method api.discover).result.live
$track = (Invoke-KjLive @kj -Method tracks.list -Fields "$revision 0 128").result.items[0]
$clip = (Invoke-KjLive @kj -Method clips.list -Fields "$revision $($track.id) 0 128").result.items[0]
$notes = (Invoke-KjLive @kj -Method midi.notes.list -Fields "$revision $($clip.id) 0 128").result.items
# Accentuate alternating notes in the first clip.
$commands = for ($i = 0; $i -lt $notes.Count; $i++) {
    $n = $notes[$i]
    $velocity = if ($i % 2 -eq 0) { [Math]::Min(127, $n.velocity + 12) } else { [Math]::Max(1, $n.velocity - 8) }
    "midi.edit-note $($n.id) $($n.start) $($n.duration) $($n.pitch) $velocity"
}
$preview = Invoke-KjLive @kj -Method transaction.preview -Fields $revision -Commands $commands
$preview
(Invoke-KjLive @kj -Method session.describe).result.revision
# Review the preview before submitting the same batch.
if ($preview.ok -and $preview.result.changed) {
    Invoke-KjLive @kj -Method transaction.commit -Fields $revision -Id 1 -Commands $commands
}
```

Open the first clip in the GUI, check its velocity lane and play it. Press Ctrl+Z, read the new revision and note velocities from the client, then redo with Ctrl+Shift+Z. Save As to a disposable file and reopen it. The reopened clip should keep the edited velocities and the previous session credential should be rejected. Reconnect if needed. If a transaction receives `conflict`, read the new revision and deliberately recompute the edit. To end access before reopening, call `Invoke-KjLive @kj -Method session.disconnect` or use **Session → Revoke All Access**. Remove the ticket variable with `Remove-Variable kj`.

The [MCP adapter](mcp.md) consumes this revisioned query and command boundary with its own cancellation and permission mapping. Embedded scripts need a separate execution budget and share the same document authority and registry.
