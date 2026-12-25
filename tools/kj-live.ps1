#requires -Version 7.0
# Dot-source to use the Windows reference client. Keep tickets in variables.

function Get-KjLiveEndpoint {
    [IO.Directory]::GetFiles('\\.\pipe\') |
        ForEach-Object { [IO.Path]::GetFileName($_) } |
        Where-Object { $_ -cmatch '^kj-live-v1-[0-9]+$' }
}

function Read-KjLiveBytes($Stream, [byte[]]$Buffer, $Token) {
    $offset = 0
    while ($offset -lt $Buffer.Length) {
        $read = $Stream.ReadAsync($Buffer, $offset, $Buffer.Length - $offset, $Token).GetAwaiter().GetResult()
        if ($read -eq 0) { throw 'KJ disconnected before completing the response.' }
        $offset += $read
    }
}

function Invoke-KjLiveFrame {
    param(
        [Parameter(Mandatory)][ValidatePattern('^kj-live-v1-[0-9]+$')][string]$Endpoint,
        [Parameter(Mandatory)][AllowEmptyString()][string]$Frame
    )
    $stream = [IO.Pipes.NamedPipeClientStream]::new(
        '.', $Endpoint, [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous,
        [Security.Principal.TokenImpersonationLevel]::Identification)
    $deadline = [Threading.CancellationTokenSource]::new(10000)
    $utf8 = [Text.UTF8Encoding]::new($false, $true)
    try {
        $null = $stream.ConnectAsync(3000, $deadline.Token).GetAwaiter().GetResult()
        $body = $utf8.GetBytes($Frame)
        $header = [BitConverter]::GetBytes([uint32]$body.Length)
        $null = $stream.WriteAsync($header, 0, $header.Length, $deadline.Token).GetAwaiter().GetResult()
        if ($body.Length -le 136KB) {
            $null = $stream.WriteAsync($body, 0, $body.Length, $deadline.Token).GetAwaiter().GetResult()
        }
        Read-KjLiveBytes $stream $header $deadline.Token
        $size = [BitConverter]::ToUInt32($header, 0)
        if ($size -eq 0 -or $size -gt 2MB) { throw 'Invalid KJ response length.' }
        $body = [byte[]]::new($size)
        Read-KjLiveBytes $stream $body $deadline.Token
        $stream.WriteByte(0)
        $utf8.GetString($body) | ConvertFrom-Json
    } finally {
        $deadline.Dispose()
        $stream.Dispose()
    }
}

function Invoke-KjLive {
    param(
        [Parameter(Mandatory)][string]$Endpoint,
        [Parameter(Mandatory)][ValidatePattern('^[a-z]+([.-][a-z]+)+$')][string]$Method,
        [ValidatePattern('^(-|[0-9a-f]{64})$')][string]$Session = '-',
        [ValidatePattern('^(-|[0-9a-f]{64})$')][string]$Ticket = '-',
        [uint64]$Id = 1,
        [string]$Fields = '',
        [string[]]$Commands
    )
    if ($Fields -match '[\r\n]') { throw 'Live fields must be on one record.' }
    $frame = "KJ-LIVE 1 $Id $Method $Session $Ticket $Fields`n"
    if ($null -ne $Commands) { $frame += "KJ-EDIT 1`n" + ($Commands -join "`n") + "`n" }
    Invoke-KjLiveFrame -Endpoint $Endpoint -Frame $frame
}

# The source and the JSON arguments follow the header as they are, after their byte counts.
function Invoke-KjScript {
    param(
        [Parameter(Mandatory)][string]$Endpoint, [Parameter(Mandatory)][string]$Session, [Parameter(Mandatory)][string]$Ticket,
        [Parameter(Mandatory)][uint64]$Id, [Parameter(Mandatory)][string]$Base, [Parameter(Mandatory)][string]$Source,
        [ValidateSet('check', 'read', 'preview', 'commit')][string]$Mode = 'preview',
        [string]$Json = '', [string]$Step = 'Script'
    )
    $utf8 = [Text.UTF8Encoding]::new($false)
    $sizes = "$($utf8.GetByteCount($Source)) $($utf8.GetByteCount($Json))"
    Invoke-KjLiveFrame -Endpoint $Endpoint -Frame "KJ-LIVE 1 $Id script.run $Session $Ticket $Base $Mode 7 `"$Step`"`nKJ-SCRIPT 1`n$sizes`n$Source$Json"
}

function Request-KjLiveAccess {
    param(
        [Parameter(Mandatory)][string]$Endpoint, [Parameter(Mandatory)][string]$Label,
        [ValidateSet('project.read','project.write','transport.read','transport.control','device.read')]
        [string[]]$Scopes
    )
    $hello = Invoke-KjLive -Endpoint $Endpoint -Method 'session.hello'
    if (!$hello.ok) { throw "Discovery failed ($($hello.error.code))." }
    $sessionId = $hello.result.session
    $name = '"' + $Label.Replace('\', '\\').Replace('"', '\"') + '"'
    $method = 'session.request'
    if ($Scopes) {
        if ($hello.result.runtimeVersion -ne 1) { throw 'The desktop does not support scoped runtime pairing.' }
        $method = 'session.request-scopes'
        $name += ' ' + ($Scopes -join ',')
    }
    $request = Invoke-KjLive -Endpoint $Endpoint -Method $method -Session $sessionId -Fields $name
    if (!$request.ok) { throw "Pairing failed ($($request.error.code))." }
    @{ Endpoint = $Endpoint; Session = $sessionId; Ticket = $request.result.ticket }
}
