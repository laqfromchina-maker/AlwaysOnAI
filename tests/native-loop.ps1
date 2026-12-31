# Run after native\build.ps1 -Test. All traffic stays on IPv4 loopback.
[CmdletBinding()]
param()

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'
$bin = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\native'
$utf8 = [Text.UTF8Encoding]::new($false, $true)
$steps = @(
    @{name='read_file'; args=@{path='in.txt'}}
    @{name='write_file'; args=@{path='out.txt'; content='step1'}}
    @{name='edit_file'; args=@{path='out.txt'; old_text='step1'; new_text='pass'}}
)

function Read-MockRequest([IO.Stream]$Stream, [int]$Port) {
    $Stream.ReadTimeout = 5000
    $Stream.WriteTimeout = 5000
    $header = [byte[]]::new(16384)
    $n = 0
    do {
        $b = $Stream.ReadByte()
        if ($b -lt 0 -or $n -ge $header.Length) { throw 'Incomplete or oversized request header' }
        $header[$n++] = $b
    } until ($n -ge 4 -and $header[$n-4] -eq 13 -and $header[$n-3] -eq 10 -and
             $header[$n-2] -eq 13 -and $header[$n-1] -eq 10)
    $head = [Text.Encoding]::ASCII.GetString($header, 0, $n)
    if ($head -cnotmatch '^POST /v1/chat/completions HTTP/1\.1\r\n' -or
        $head -notmatch "(?im)^Host: 127\.0\.0\.1:$Port\r?$" -or
        $head -cnotmatch '(?m)^Authorization: Bearer mock-test\r?$' -or
        $head -notmatch '(?im)^Content-Type:\s*application/json\b' -or
        $head -notmatch '(?im)^Content-Length:[ \t]*(\d+)[ \t]*\r?$') {
        throw 'Expected a JSON POST to chat/completions with Content-Length'
    }
    $length = [int]$Matches[1]
    if ($length -le 0 -or $length -gt 524288) { throw 'Invalid request size' }
    $bytes = [byte[]]::new($length)
    for ($n = 0; $n -lt $length; $n += $count) {
        $count = $Stream.Read($bytes, $n, $length - $n)
        if (!$count) { throw 'Unexpected end of request body' }
    }
    return ConvertFrom-Json -InputObject ($utf8.GetString($bytes))
}

function Test-MockRequest($Body, [int]$Step) {
    if ($Body.model -cne 'mock' -or $Body.stream -isnot [bool] -or $Body.stream) { throw 'Invalid model or streaming setting' }
    $names = @($Body.tools | ForEach-Object {
        if ($_.type -cne 'function' -or $_.function.parameters.type -cne 'object') {
            throw 'Malformed tool definition'
        }
        $_.function.name
    })
    foreach ($s in $steps) {
        if ($names -cnotcontains $s.name) { throw "Missing definition for $($s.name)" }
    }
    $m = $Body.messages
    if ($m.Count -ne (2 + 2*$Step) -or $m[0].role -cne 'system' -or !$m[0].content -or
        $m[1].role -cne 'user' -or $m[1].content -cne 'mock') { throw 'Unexpected conversation prefix or length' }
    for ($i = 0; $i -lt $Step; $i++) {
        $assistant = $m[2 + 2*$i]
        $result = $m[3 + 2*$i]
        $call = $assistant.tool_calls[0]
        if ($assistant.role -cne 'assistant' -or $assistant.tool_calls.Count -ne 1 -or
            $call.type -cne 'function' -or $call.id -cne "step-$i" -or
            $call.function.name -cne $steps[$i].name -or $call.function.arguments -isnot [string] -or
            $result.role -cne 'tool' -or $result.tool_call_id -cne $call.id -or !$result.content) {
            throw "Tool call/result mismatch at step $i"
        }
        $argsSent = ConvertFrom-Json -InputObject $call.function.arguments
        foreach ($key in $steps[$i].args.Keys) {
            if ($argsSent.$key -cne $steps[$i].args[$key]) { throw "Incorrect argument $key at step $i" }
        }
        if ($i -eq 0 -and $result.content -cne 'seed-123') { throw 'Wrong read_file content' }
        # The file tool returns the encoding on a successful write or edit.
        if ($i -gt 0 -and $result.content -notmatch 'UTF-8') { throw "File change failed at step $i" }
    }
}

function Send-MockResponse([IO.Stream]$Stream, [string]$Model, [int]$Step, [bool]$Bad) {
    $finish = 'stop'
    $message = @{role='assistant'; content='OK'}
    if ($Step -lt 3) {
        $s = if ($Bad) { $steps[1] } else { $steps[$Step] }
        $message.tool_calls = @(@{id="step-$Step"; type='function'; function=@{
            name=$s.name; arguments=(ConvertTo-Json -InputObject $s.args -Compress)
        }})
        if (!$Bad) { $finish = 'tool_calls'; $message.content = $null }
    }
    $reply = @{id="mock-$Step"; object='chat.completion'; model=$Model
        choices=@(@{index=0; finish_reason=$finish; message=$message})}
    $data = $utf8.GetBytes((ConvertTo-Json -InputObject $reply -Depth 12 -Compress))
    $writer = [IO.BinaryWriter]::new($Stream, $utf8, $true)
    try {
        $header = "HTTP/1.1 200 OK`r`nContent-Type: application/json`r`nConnection: close`r`n"
        if ($Step -eq 1) {
            $writer.Write($utf8.GetBytes($header + "Transfer-Encoding: chunked`r`n`r`n"))
            $offset = 0
            foreach ($size in 7, 19, ($data.Length - 26)) {
                $writer.Write($utf8.GetBytes($size.ToString('X') + "`r`n"))
                $writer.Write($data, $offset, $size)
                $writer.Write($utf8.GetBytes("`r`n"))
                $offset += $size
            }
            $writer.Write($utf8.GetBytes("0`r`n`r`n"))
        } else {
            $writer.Write($utf8.GetBytes($header + "Content-Length: $($data.Length)`r`n`r`n"))
            $writer.Write($data)
        }
    } finally { $writer.Dispose() }
}

function Invoke-NativeLoop([string]$Variant, [bool]$Bad) {
    $exe = Join-Path $bin "Tests-$Variant.exe"
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Missing $exe. Run native\build.ps1 -Test first." }
    $mode = if ($Bad) { '--bad' } else { '--loop' }
    $rounds = if ($Bad) { 1 } else { 4 }
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $process = $null
    try {
        $listener.Start()
        $info = [Diagnostics.ProcessStartInfo]::new($exe, "$mode $($listener.LocalEndpoint.Port)")
        $info.WorkingDirectory = $bin
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        $process = [Diagnostics.Process]::Start($info)
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        for ($step = 0; $step -lt $rounds; $step++) {
            $clock = [Diagnostics.Stopwatch]::StartNew()
            while (!$listener.Pending()) {
                if ($process.WaitForExit(20)) { throw "Tests-$Variant $mode exited before request $step. $($stderr.Result) $($stdout.Result)" }
                if ($clock.ElapsedMilliseconds -gt 10000) { throw "Request $step timed out" }
            }
            $client = $listener.AcceptTcpClient()
            try {
                $stream = $client.GetStream()
                $body = Read-MockRequest $stream $listener.LocalEndpoint.Port
                Test-MockRequest $body $step
                Send-MockResponse $stream $body.model $step $Bad
            } finally { $client.Close() }
        }
        $clock.Restart()
        while (!$process.WaitForExit(20)) {
            if ($listener.Pending()) { throw "Unexpected extra request after $mode" }
            if ($clock.ElapsedMilliseconds -gt 5000) { throw 'Test executable did not exit' }
        }
        if ($process.ExitCode -ne 0 -or $stdout.Result -cnotmatch '\bPASS\b') {
            throw "Tests-$Variant $mode failed ($($process.ExitCode)). $($stderr.Result) $($stdout.Result)"
        }
        Write-Output "PASS Tests-$Variant $mode ($rounds requests)"
    } finally {
        $listener.Stop()
        if ($null -ne $process) {
            if (!$process.HasExited) { $process.Kill(); [void]$process.WaitForExit(2000) }
            $process.Dispose()
        }
    }
}

foreach ($variant in 'XP', '98') {
    Invoke-NativeLoop $variant $false
    Invoke-NativeLoop $variant $true
}
