# winlib.dll's exports called from PowerShell through Add-Type's P/Invoke
# (docs/windows.md §3.4, test/windows/run.sh): C# compiled by the .NET
# Framework that ships with Windows, calling the Mote DLL in the current
# directory as a C caller would.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$dll = (Join-Path (Get-Location) 'winlib.dll').Replace('\', '\\')
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class WinLib {
    [DllImport("$dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern uint mote_crc32(byte[] data, UIntPtr len);
    [DllImport("$dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern uint mote_calls();
    [DllImport("$dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern double mote_mix(byte a, short b, uint c, ulong d, double e, float f, int g, ulong h);
    [DllImport("$dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern ulong mote_sum_squares(uint n);
}
"@
$b = [Text.Encoding]::ASCII.GetBytes('123456789')
$c = [WinLib]::mote_crc32($b, [UIntPtr]::new([uint64]9))
"P/Invoke: crc32 `"123456789`" = 0x{0:X8}, calls = {1}" -f $c, [WinLib]::mote_calls()
"P/Invoke: mix = {0}" -f [WinLib]::mote_mix(1, -2, 3, 4, 0.25, 0.5, -7, 6).ToString([Globalization.CultureInfo]::InvariantCulture)
"P/Invoke: sum of squares below 1000 = {0}" -f [WinLib]::mote_sum_squares(1000)
