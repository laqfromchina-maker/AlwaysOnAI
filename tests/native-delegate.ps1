# A single, local endpoint for the parent and both concurrent child calls.
[CmdletBinding()]
param()
Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'
$bin = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\native'
$utf8 = [Text.UTF8Encoding]::new($false, $true)
$answers = @{first='one'; second='two'}

function Receive-DelegateRequest($Listener, $Process, [string]$Stage) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while (!$Listener.Pending()) {
        if ($Process.WaitForExit(20)) { throw "Test exited before $Stage" }
        if ($timer.ElapsedMilliseconds -ge 10000) { throw "Timed out waiting for $Stage" }
    }
    $client = $Listener.AcceptTcpClient()
    try {
        $stream = $client.GetStream()
        $stream.ReadTimeout = 5000
        $stream.WriteTimeout = 5000
        $buffer = [byte[]]::new(16384)
        $n = 0
        do {
            $b = $stream.ReadByte()
            if ($b -lt 0 -or $n -eq $buffer.Length) { throw "Incomplete or oversized header for $Stage" }
            $buffer[$n++] = $b
        } until ($n -ge 4 -and $buffer[$n-4] -eq 13 -and $buffer[$n-3] -eq 10 -and
                 $buffer[$n-2] -eq 13 -and $buffer[$n-1] -eq 10)
        $head = [Text.Encoding]::ASCII.GetString($buffer, 0, $n)
        $port = $Listener.LocalEndpoint.Port
        if ($head -cnotmatch '^POST /v1/chat/completions HTTP/1\.1\r\n' -or
            $head -notmatch "(?im)^Host: 127\.0\.0\.1:$port\r?$" -or
            $head -cnotmatch '(?m)^Authorization: Bearer mock-test\r?$' -or
            $head -notmatch '(?im)^Content-Type:\s*application/json\b' -or
            $head -notmatch '(?im)^Content-Length:[ \t]*(\d+)[ \t]*\r?$') {
            throw "Wrong endpoint, credentials or headers for $Stage"
        }
        $length = [int]$Matches[1]
        if ($length -le 0 -or $length -gt 524288) { throw "Invalid request length for $Stage" }
        $data = [byte[]]::new($length)
        for ($n = 0; $n -lt $length; $n += $count) {
            $count = $stream.Read($data, $n, $length-$n)
            if (!$count) { throw "Incomplete body for $Stage" }
        }
        $body = ConvertFrom-Json -InputObject ($utf8.GetString($data))
        if ($body.model -cne 'mock' -or $body.reasoning_effort -cne 'high' -or
            $body.messages[0].role -cne 'system' -or !$body.messages[0].content) {
            throw "Wrong model, reasoning effort or system message for $Stage"
        }
        return @{client=$client; body=$body}
    } catch {
        $client.Close()
        throw
    }
}

function Send-DelegateReply($Request, [string]$Text) {
    $message = @{role='assistant'; content=$Text}
    $finish = 'stop'
    if (!$Text) {
        $finish = 'tool_calls'
        $message.content = $null
        $message.tool_calls = @(foreach ($task in 'first','second') {
            $arg = ConvertTo-Json -InputObject @{task=$task; strategy='parallel'} -Compress
            @{id="call-$task"; type='function'; function=@{name='delegate_task'; arguments=$arg}}
        })
    }
    $reply = @{id='group'; object='chat.completion'; model='mock'
        choices=@(@{index=0; finish_reason=$finish; message=$message})}
    $data = $utf8.GetBytes((ConvertTo-Json -InputObject $reply -Depth 10 -Compress))
    $head = $utf8.GetBytes("HTTP/1.1 200 OK`r`nContent-Type: application/json`r`nConnection: close`r`nContent-Length: $($data.Length)`r`n`r`n")
    $stream = $Request.client.GetStream()
    $stream.Write($head, 0, $head.Length)
    $stream.Write($data, 0, $data.Length)
    $Request.client.Close()
}

function Test-ParentMessages($Body, [bool]$Continued) {
    $m = $Body.messages
    $length = if ($Continued) { 9 } else { 6 }
    $tools = @($Body.tools | ForEach-Object { $_.function.name })
    if ($tools -cnotcontains 'delegate_task' -or $m.Count -ne $length) { throw 'Parent tools or history count incorrect' }
    $prefix = @('q2','a2','q3','a3','group')
    for ($i = 0; $i -lt $prefix.Count; ++$i) {
        $role = if ($i % 2) { 'assistant' } else { 'user' }
        if ($m[$i+1].role -cne $role -or $m[$i+1].content -cne $prefix[$i]) {
            throw 'Only the two most recent complete turns should precede group'
        }
    }
    if (!$Continued) { return }
    if ($m[6].role -cne 'assistant' -or $m[6].tool_calls.Count -ne 2) { throw 'Missing parent tool calls' }
    foreach ($task in 'first','second') {
        $call = @($m[6].tool_calls | Where-Object { $_.id -ceq "call-$task" })
        $result = @($m[7,8] | Where-Object { $_.role -ceq 'tool' -and $_.tool_call_id -ceq "call-$task" })
        if ($call.Count -ne 1 -or $call[0].function.name -cne 'delegate_task' -or
            $result.Count -ne 1 -or $result[0].content -cne $answers[$task]) {
            throw "Parent did not receive the correct tool result for $task"
        }
        $arg = ConvertFrom-Json -InputObject $call[0].function.arguments
        if ($arg.task -cne $task -or $arg.strategy -cne 'parallel') { throw 'Changed delegate arguments' }
    }
}

function Invoke-DelegateTest([string]$Variant) {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $proc = $null
    $requests = @()
    try {
        $listener.Start()
        $exe = Join-Path $bin "Tests-$Variant.exe"
        $info = [Diagnostics.ProcessStartInfo]::new($exe, "--delegate $($listener.LocalEndpoint.Port)")
        $info.WorkingDirectory = $bin
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $info.RedirectStandardError = $true
        $proc = [Diagnostics.Process]::Start($info)
        $stdout = $proc.StandardOutput.ReadToEndAsync()
        $stderr = $proc.StandardError.ReadToEndAsync()
        $requests += Receive-DelegateRequest $listener $proc 'parent'
        Test-ParentMessages $requests[0].body $false
        Send-DelegateReply $requests[0] ''

        # Neither child gets a reply until both bodies arrive. A serial
        # implementation will time out here rather than passing by accident.
        $children = @{}
        foreach ($i in 1,2) {
            $requests += Receive-DelegateRequest $listener $proc "concurrent child $i"
            $body = $requests[$i].body
            $m = $body.messages
            if ($body.PSObject.Properties['tools'] -or $m.Count -ne 2 -or
                $m[1].role -cne 'user' -or $answers.Keys -cnotcontains $m[1].content -or
                $children.ContainsKey($m[1].content)) {
                throw "Child $i must contain just its task, no tools or history"
            }
            $children[$m[1].content] = $requests[$i]
        }
        foreach ($task in 'second','first') { Send-DelegateReply $children[$task] $answers[$task] }
        $requests += Receive-DelegateRequest $listener $proc 'parent continuation'
        Test-ParentMessages $requests[3].body $true
        Send-DelegateReply $requests[3] 'OK'
        if (!$proc.WaitForExit(5000)) { throw 'No exit after final reply' }
        if ($listener.Pending() -or $proc.ExitCode -ne 0 -or $stdout.Result -cnotmatch '\bPASS\b') {
            throw "Tests-$Variant --delegate failed. $($stderr.Result) $($stdout.Result)"
        }
        Write-Output "PASS Tests-$Variant --delegate (two parallel requests and parent continuation)"
    } finally {
        foreach ($req in $requests) { $req.client.Close() }
        $listener.Stop()
        if ($null -ne $proc) {
            if (!$proc.HasExited) { $proc.Kill(); [void]$proc.WaitForExit(2000) }
            $proc.Dispose()
        }
    }
}

foreach ($variant in 'XP','98') { Invoke-DelegateTest $variant }
