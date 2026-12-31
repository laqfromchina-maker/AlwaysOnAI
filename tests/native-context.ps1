# Keep all requests on a loopback socket. Validate the actual serialized
# history, including the complete content of each surviving response.
[CmdletBinding()]
param()
Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'
$bin = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\native'
$utf8 = [Text.UTF8Encoding]::new($false, $true)
$cases = @(
    @{name='budget-1m';   min=32; max=32; usage=410021}
    @{name='budget-256k'; min=3;  max=31; usage=221013}
    @{name='budget-8k';   min=2;  max=2;  usage=101}
    @{name='model-8k';    min=2;  max=2;  usage=102}
    @{name='auto-8k';     min=2;  max=2;  usage=103}
    @{name='no-history';  min=0;  max=0;  usage=55}
    @{name='auto-summary';    stage='summarize'; usage=6011}
    @{name='auto-summary';    stage='compacted'; usage=201}
    @{name='summary-failure'; stage='empty';     usage=6012}
    @{name='summary-failure'; stage='fallback';  usage=202}
    @{name='provider-retry';  stage='reject';    usage=0}
    @{name='provider-retry';  stage='summarize'; usage=1420}
    @{name='provider-retry';  stage='compacted'; usage=203}
)

function Test-CompactionRequest($Request, $Case) {
    $m = $Request.messages
    if ($Request.model -cne 'mock' -or $m.Count -lt 2 -or $m[0].role -cne 'system' -or !$m[0].content) {
        throw "Missing model or system prompt for $($Case.name)"
    }
    $content = ($m | ForEach-Object { $_.content }) -join "`n"
    $first = $content.Contains(('u' * 512))
    $summary = $content.Contains('mock-summary-retained')
    if ($Case.stage -in 'summarize','empty') {
        if ($Request.PSObject.Properties['tools'] -or $m[0].content -notmatch 'summary' -or
            !$first -or $content.Contains($Case.name)) {
            throw "Expected an isolated summary of older history for $($Case.name)"
        }
    } else {
        $tail = @('keep-1','one','keep-2','two',$Case.name)
        if ($m.Count -lt 6) { throw "Recent pairs missing for $($Case.name)" }
        for ($i = 0; $i -lt $tail.Count; ++$i) {
            $role = if ($i % 2) { 'assistant' } else { 'user' }
            $message = $m[$m.Count - $tail.Count + $i]
            if ($message.role -cne $role -or $message.content -cne $tail[$i]) {
                throw "Recent turns or question changed for $($Case.name)"
            }
        }
        if ($Case.stage -eq 'reject') {
            if (!$first -or $summary -or !$content.Contains(('v' * 2100))) { throw 'Premature provider compaction' }
        } elseif ($Case.stage -eq 'compacted') {
            if (!$summary -or $first) { throw "Summary not substituted for $($Case.name)" }
        } elseif ($Case.stage -eq 'fallback') {
            if ($summary -or $first) { throw 'Failed summary did not fall back to a bounded history' }
        }
    }
    Write-Output "$($Case.name)  $($Case.stage) validated"
}

function Read-ContextRequest($Stream, [int]$Port, $Case) {
    $header = [byte[]]::new(16384)
    $n = 0
    do {
        $b = $Stream.ReadByte()
        if ($b -lt 0 -or $n -eq $header.Length) { throw 'Invalid HTTP header' }
        $header[$n++] = $b
    } until ($n -ge 4 -and $header[$n-4] -eq 13 -and $header[$n-3] -eq 10 -and
             $header[$n-2] -eq 13 -and $header[$n-1] -eq 10)
    $head = [Text.Encoding]::ASCII.GetString($header, 0, $n)
    if ($head -cnotmatch '^POST /v1/chat/completions HTTP/1\.1\r\n' -or
        $head -notmatch "(?im)^Host: 127\.0\.0\.1:$Port\r?$" -or
        $head -cnotmatch '(?m)^Authorization: Bearer mock-test\r?$' -or
        $head -notmatch '(?im)^Content-Length:[ \t]*(\d+)[ \t]*\r?$') {
        throw 'Wrong endpoint, test credential or body length'
    }
    $length = [int]$Matches[1]
    if ($length -le 0 -or $length -gt 2MB) { throw "Invalid body size $length" }
    if ($Case.name -eq 'budget-1m' -and $length -le 512KB) { throw 'Large request was truncated' }
    $data = [byte[]]::new($length)
    for ($offset = 0; $offset -lt $length; $offset += $count) {
        $count = $Stream.Read($data, $offset, $length - $offset)
        if (!$count) { throw 'Unexpected end of request' }
    }
    $request = ConvertFrom-Json -InputObject ($utf8.GetString($data))
    if ($Case.ContainsKey('stage')) { Test-CompactionRequest $request $Case; return }
    $m = $request.messages
    if ($request.model -cne 'mock' -or $m.Count -lt 2 -or $m.Count % 2 -ne 0 -or
        $m[0].role -cne 'system' -or !$m[0].content -or
        $m[-1].role -cne 'user' -or $m[-1].content -cne $Case.name) {
        throw "Incorrect system message, current question or pair count for $($Case.name)"
    }
    $pairs = ($m.Count - 2) / 2
    if ($pairs -lt $Case.min -or $pairs -gt $Case.max) {
        throw "Expected $($Case.min)..$($Case.max) pairs for $($Case.name), got $pairs"
    }
    for ($i = 0; $i -lt $pairs; ++$i) {
        $turn = [int](33 - $pairs + $i)
        $user = $m[1 + 2*$i]
        $assistant = $m[2 + 2*$i]
        $expected = if ($turn -gt 30) { "a$turn" }
                    else { [string]::new([char](97 + ($turn - 1) % 26), 40KB) }
        if ($user.role -cne 'user' -or $user.content -cne "q$turn" -or
            $assistant.role -cne 'assistant' -or ![string]::Equals($assistant.content, $expected, [StringComparison]::Ordinal)) {
            throw "Missing, partial or reordered turn $turn for $($Case.name)"
        }
    }
    Write-Output "$($Case.name)  $pairs complete pairs, $length request bytes"
}

function Send-ContextReply($Stream, $Case) {
    $tokens = $Case.usage
    $status = '200 OK'
    $text = 'context-ok'
    if ($Case.ContainsKey('stage')) {
        if ($Case.stage -eq 'empty') { $text = '' }
        if ($Case.stage -eq 'summarize') { $text = 'mock-summary-retained' }
    }
    $response = @{
        choices = @(@{index=0; finish_reason='stop'; message=@{role='assistant'; content=$text}})
        usage = @{prompt_tokens=$tokens; completion_tokens=2; total_tokens=($tokens+2)}
    }
    if ($Case.ContainsKey('stage') -and $Case.stage -eq 'reject') {
        $status = '400 Bad Request'
        $response = @{error=@{code='context_length_exceeded'}}
    }
    $body = $utf8.GetBytes((ConvertTo-Json -InputObject $response -Depth 6 -Compress))
    $head = $utf8.GetBytes("HTTP/1.1 $status`r`nContent-Type: application/json`r`nConnection: close`r`nContent-Length: $($body.Length)`r`n`r`n")
    $Stream.Write($head, 0, $head.Length)
    $Stream.Write($body, 0, $body.Length)
}

function Invoke-ContextTest([string]$Variant) {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $proc = $null
    try {
        $listener.Start()
        $port = $listener.LocalEndpoint.Port
        $exe = Join-Path $bin "Tests-$Variant.exe"
        $info = [Diagnostics.ProcessStartInfo]::new($exe, "--context $port")
        $info.WorkingDirectory = $bin
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $info.RedirectStandardError = $true
        $proc = [Diagnostics.Process]::Start($info)
        $stdout = $proc.StandardOutput.ReadToEndAsync()
        $stderr = $proc.StandardError.ReadToEndAsync()
        foreach ($case in $cases) {
            $timer = [Diagnostics.Stopwatch]::StartNew()
            while (!$listener.Pending()) {
                if ($proc.WaitForExit(20)) { throw "Exited before $($case.name). $($stderr.Result) $($stdout.Result)" }
                if ($timer.ElapsedMilliseconds -gt 15000) { throw "Timeout waiting for $($case.name)" }
            }
            $client = $listener.AcceptTcpClient()
            try {
                $stream = $client.GetStream()
                $stream.ReadTimeout = $stream.WriteTimeout = 10000
                Read-ContextRequest $stream $port $case
                Send-ContextReply $stream $case
            } finally { $client.Close() }
        }
        $timer.Restart()
        while (!$proc.WaitForExit(20)) {
            if ($listener.Pending()) { throw 'Unexpected extra context request' }
            if ($timer.ElapsedMilliseconds -gt 5000) { throw 'Test process did not exit' }
        }
        if ($proc.ExitCode -ne 0 -or $stdout.Result -cnotmatch 'reported prompt usage PASS') {
            throw "Tests-$Variant --context failed. $($stderr.Result) $($stdout.Result)"
        }
        Write-Output "PASS Tests-$Variant --context ($($cases.Count) requests)"
    } finally {
        $listener.Stop()
        if ($null -ne $proc) {
            if (!$proc.HasExited) { $proc.Kill(); [void]$proc.WaitForExit(2000) }
            $proc.Dispose()
        }
    }
}

foreach ($variant in 'XP','98') { Invoke-ContextTest $variant }
