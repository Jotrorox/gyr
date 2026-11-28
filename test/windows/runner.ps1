# The Windows side of test/windows/remote.sh's fast path (docs/windows.md
# §6.2): a loop that takes runs over a TCP connection on 127.0.0.1 (which
# runner.sh forwards from the Mac's own 127.0.0.1 through the ssh session
# this runs in), so that a run costs no ssh session and no PowerShell of
# its own. One run a connection, one connection at a time:
#
#   request:  "MWR1", then four u32-prefixed byte strings (little-endian
#             lengths): the image's file name, the command line's tail
#             (quoted as CommandLineToArgvW reads it back), the run's stdin,
#             the image
#   reply:    frames [kind u8][len u32][bytes]: 1 stdout, 2 stderr, 3 the
#             exit code (an i32), 4 the runner's own error
#
# The image runs in a directory of its own under -Dir, removed after; a
# client that goes away (remote.sh stopped: --until, ^C) ends the run.
param([int]$Port = 50731, [string]$Dir = 'C:\mote')
$ErrorActionPreference = 'Stop'
$listener = New-Object Net.Sockets.TcpListener([Net.IPAddress]::Loopback, $Port)
$listener.Start()
# runner.sh stop ends this process by its id: Windows's sshd does not end
# a closed session's processes
Set-Content -Path (Join-Path $Dir "runner-$Port.pid") -Value $PID
[Console]::Out.WriteLine("runner: listening on 127.0.0.1:$Port")
[Console]::Out.Flush()

function Read-Exact($s, [int]$n) {
    $b = New-Object byte[] $n
    $o = 0
    while ($o -lt $n) {
        $k = $s.Read($b, $o, $n - $o)
        if ($k -le 0) { throw 'the client went away' }
        $o += $k
    }
    return ,$b
}

function Read-Str($s) {
    $h = Read-Exact $s 4
    return ,(Read-Exact $s ([BitConverter]::ToInt32($h, 0)))
}

function Send-Frame($s, [byte]$kind, [byte[]]$data, [int]$len) {
    $h = New-Object byte[] 5
    $h[0] = $kind
    [BitConverter]::GetBytes([int]$len).CopyTo($h, 1)
    $s.Write($h, 0, 5)
    if ($len -gt 0) { $s.Write($data, 0, $len) }
}

function Gone($c) {
    try { return $c.Client.Poll(0, [Net.Sockets.SelectMode]::SelectRead) -and $c.Client.Available -eq 0 }
    catch { return $true }
}

$seq = 0
while ($true) {
    $c = $listener.AcceptTcpClient()
    $c.NoDelay = $true
    $s = $c.GetStream()
    $seq++
    $d = Join-Path $Dir ("fast-" + $PID + "-" + $seq)
    $p = $null
    try {
        $magic = [Text.Encoding]::ASCII.GetString((Read-Exact $s 4))
        if ($magic -ne 'MWR1') { throw "not a run: '$magic'" }
        $name = [Text.Encoding]::UTF8.GetString((Read-Str $s))
        $line = [Text.Encoding]::UTF8.GetString((Read-Str $s))
        $stdin = Read-Str $s
        $image = Read-Str $s
        New-Item -ItemType Directory -Force $d | Out-Null
        $exe = Join-Path $d $name
        [IO.File]::WriteAllBytes($exe, $image)
        $si = New-Object Diagnostics.ProcessStartInfo
        $si.FileName = $exe
        $si.Arguments = $line
        $si.WorkingDirectory = $d
        $si.UseShellExecute = $false
        # a console of its own (hidden), shared with its children only: a
        # console control event the program sends its process group
        # (GenerateConsoleCtrlEvent, docs/windows.md §5.5) reaches them, not
        # the runner
        $si.CreateNoWindow = $true
        $si.RedirectStandardInput = $true
        $si.RedirectStandardOutput = $true
        $si.RedirectStandardError = $true
        $p = [Diagnostics.Process]::Start($si)
        $in = $p.StandardInput.BaseStream
        $wi = $in.WriteAsync($stdin, 0, $stdin.Length)
        $out = $p.StandardOutput.BaseStream
        $err = $p.StandardError.BaseStream
        $bo = New-Object byte[] 65536
        $be = New-Object byte[] 65536
        $to = $out.ReadAsync($bo, 0, 65536)
        $te = $err.ReadAsync($be, 0, 65536)
        $closed = $false
        while ($to -or $te) {
            if (-not $closed -and $wi.IsCompleted) {
                try { $in.Close() } catch { }
                $closed = $true
            }
            $ts = @()
            if ($to) { $ts += $to }
            if ($te) { $ts += $te }
            $i = [Threading.Tasks.Task]::WaitAny([Threading.Tasks.Task[]]$ts, 200)
            if ($i -lt 0) {
                if (Gone $c) { throw 'the client went away' }
                continue
            }
            $t = $ts[$i]
            if ($to -and [object]::ReferenceEquals($t, $to)) {
                $n = $to.Result
                if ($n -le 0) { $to = $null } else { Send-Frame $s 1 $bo $n; $to = $out.ReadAsync($bo, 0, 65536) }
            } else {
                $n = $te.Result
                if ($n -le 0) { $te = $null } else { Send-Frame $s 2 $be $n; $te = $err.ReadAsync($be, 0, 65536) }
            }
        }
        $p.WaitForExit()
        Send-Frame $s 3 ([BitConverter]::GetBytes([int]$p.ExitCode)) 4
    } catch {
        if ($p -and -not $p.HasExited) { try { $p.Kill() } catch { } }
        try {
            $m = [Text.Encoding]::UTF8.GetBytes("runner: " + $_.Exception.Message)
            Send-Frame $s 4 $m $m.Length
        } catch { }
    } finally {
        if ($p) { try { $p.WaitForExit(5000) | Out-Null } catch { } }
        try { $c.Close() } catch { }
        Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue
    }
}
