# winlist.ps1: the emulator's host windows on Windows, for hostcheck.py.
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# Prints SheepRazor.exe's visible top-level windows, front to back, one per
# line: "LAYER X Y W H HWND rgn=BOX TITLE". LAYER is 1 for topmost windows
# (the overlay) and 0 for the others; BOX is the bounding box of the
# window's region, or "none". Coordinates are in physical pixels.
#
# Run it in the desktop session that shows the emulator: an SSH session
# sees no windows. With -Out the lines go to that file instead.
#
#   python3 tools/guestwin/hostcheck.py --port N --hostlist "powershell -NoProfile -ExecutionPolicy Bypass -File tools/guestwin/winlist.ps1"
param([string]$Out)
Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public class SheepWinList {
	[StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
	[DllImport("user32.dll")] public static extern IntPtr GetTopWindow(IntPtr h);
	[DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h, uint c);
	[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
	[DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
	[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
	[DllImport("user32.dll")] public static extern int GetWindowLong(IntPtr h, int i);
	[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
	[DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll")] public static extern int GetWindowRgnBox(IntPtr h, out RECT r);
	[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[SheepWinList]::SetProcessDPIAware() | Out-Null
$pids = @(Get-Process SheepRazor -ErrorAction SilentlyContinue | ForEach-Object { [uint32]$_.Id })
$lines = @()
$h = [SheepWinList]::GetTopWindow([IntPtr]::Zero)
while ($h -ne [IntPtr]::Zero) {
	$p = [uint32]0
	[SheepWinList]::GetWindowThreadProcessId($h, [ref]$p) | Out-Null
	if ($pids -contains $p -and [SheepWinList]::IsWindowVisible($h) -and -not [SheepWinList]::IsIconic($h)) {
		$r = New-Object SheepWinList+RECT
		[SheepWinList]::GetWindowRect($h, [ref]$r) | Out-Null
		$top = if (([SheepWinList]::GetWindowLong($h, -20) -band 8) -ne 0) { 1 } else { 0 }	# WS_EX_TOPMOST
		$g = New-Object SheepWinList+RECT
		$rt = [SheepWinList]::GetWindowRgnBox($h, [ref]$g)
		$rgn = if ($rt -eq 0) { "rgn=none" } else { "rgn=$($g.l),$($g.t),$($g.r),$($g.b)" }
		$sb = New-Object System.Text.StringBuilder 256
		[SheepWinList]::GetWindowText($h, $sb, 256) | Out-Null
		$lines += "$top $($r.l) $($r.t) $($r.r - $r.l) $($r.b - $r.t) $h $rgn $($sb.ToString())"
	}
	$h = [SheepWinList]::GetWindow($h, 2)	# GW_HWNDNEXT
}
if ($Out) { $lines | Out-File -Encoding ascii $Out } else { $lines }
