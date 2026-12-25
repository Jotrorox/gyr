# Run from a disposable interactive desktop. Pass an existing portable NVDA
# executable and a Windows build of examples/widgets. No installation, shared
# NVDA settings, add-ons or screen-reader flag changes are required.
param(
    [Parameter(Mandatory=$true)][string]$Nvda,
    [Parameter(Mandatory=$true)][string]$Widgets
)
$ErrorActionPreference = 'Stop'
$Nvda = (Resolve-Path -LiteralPath $Nvda).Path
$Widgets = (Resolve-Path -LiteralPath $Widgets).Path
if (Get-Process nvda,Narrator -ErrorAction SilentlyContinue) { throw 'A screen reader is already in use' }

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class GyrReaderTest {
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
}
'@
$dir = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
$cfg = Join-Path $dir 'config'
$log = Join-Path $dir 'speech.log'
$null = New-Item -ItemType Directory -Path $cfg
$reader = $null
$app = $null
try {
    @'
[general]
showWelcomeDialog = False
saveConfigurationOnExit = False
[speech]
synth = silence
[update]
autoCheck = False
startupNotification = False
allowUsageStats = False
askedAllowUsageStats = True
'@ | Set-Content -Encoding ASCII (Join-Path $cfg 'nvda.ini')
    $shell = New-Object -ComObject WScript.Shell
    $app = Start-Process $Widgets -PassThru -NoNewWindow
    for ($i=0; $i -lt 150 -and $app.MainWindowHandle -eq 0; $i++) {
        Start-Sleep -Milliseconds 100
        $app.Refresh()
    }
    if ($app.HasExited -or $app.MainWindowTitle -ne 'gui widgets') { throw 'Missing Gyr widgets window' }
    $options = "--lang=en --minimal --disable-addons --no-sr-flag --config-path=`"$cfg`" --log-level=5 --log-file=`"$log`""
    $reader = Start-Process $Nvda -ArgumentList $options -PassThru
    Start-Sleep -Seconds 8
    if ($reader.HasExited) { throw 'NVDA failed to start' }
    $null = $shell.AppActivate($app.Id)
    $null = [GyrReaderTest]::SetForegroundWindow($app.MainWindowHandle)
    Start-Sleep -Milliseconds 650
    foreach ($key in @('{TAB}', 'Orb', '{TAB}', ' ', ' ', '{TAB}', '{RIGHT}', '{TAB}', '+{TAB}', '+{TAB}', '+{TAB}')) {
        if ([GyrReaderTest]::GetForegroundWindow() -ne $app.MainWindowHandle) {
            throw 'Gyr lost the foreground. Stopping keyboard input.'
        }
        if ($key -eq '{RIGHT}') {
            # SendKeys reports keypad 6 without the extended flag.
            [GyrReaderTest]::keybd_event(0x27, 0x4D, 1, [UIntPtr]::Zero)
            [GyrReaderTest]::keybd_event(0x27, 0x4D, 3, [UIntPtr]::Zero)
        } else {
            $shell.SendKeys($key)
        }
        Start-Sleep -Milliseconds 1250
    }
    $spoken = Get-Content -LiteralPath $log | Where-Object { $_ -match '^Speaking ' }
    foreach ($phrase in @("your name.*edit", "dark.*check box", "'checked'", "volume.*slider.*40", "'42'", "add a line.*button", "your name.*edit.*Orb")) {
        if (!($spoken -match $phrase)) { throw "Missing NVDA announcement matching $phrase" }
    }
    Write-Output 'ok    NVDA announced the field and value, toggle, slider adjustment and button'
} finally {
    if ($reader -and !$reader.HasExited) {
        $stop = Start-Process $Nvda -ArgumentList '--quit --minimal --no-sr-flag --no-logging' -PassThru
        $null = $stop.WaitForExit(6000)
        if (!$reader.WaitForExit(7000)) { $reader.Kill() }
    }
    if ($app -and !$app.HasExited) {
        $null = $app.CloseMainWindow()
        if (!$app.WaitForExit(5000)) { $app.Kill() }
    }
    Remove-Item -LiteralPath $dir -Recurse -Force
}
