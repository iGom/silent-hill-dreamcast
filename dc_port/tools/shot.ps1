# Screenshots of Flycast's game window at given seconds after a start time.
#   shot.ps1 -ProcId <pid> -Times "5,8,12" -OutDir <dir>
# Flycast also opens a "Flycast Serial Output" console, which is what
# MainWindowHandle returns; the game window is picked by enumerating the
# process's visible top-level windows and skipping that one. PrintWindow is
# used so a capture never contains other windows of the desktop.
param([int]$ProcId, [string]$Times, [string]$OutDir, [switch]$Serial)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class W {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, System.Text.StringBuilder s, int n);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  public static IntPtr GameWindow(uint want, bool serial) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, l) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid != want || !IsWindowVisible(h)) return true;
      var sb = new System.Text.StringBuilder(256); GetWindowText(h, sb, 256);
      if (sb.ToString().Contains("Serial") != serial) return true;
      found = h; return false;
    }, IntPtr.Zero);
    return found;
  }
}
"@
$p = Get-Process -Id $ProcId
$t0 = Get-Date
foreach ($t in $Times.Split(',')) {
  $wait = [double]$t - ((Get-Date) - $t0).TotalSeconds
  if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
  $h = [W]::GameWindow([uint32]$ProcId, [bool]$Serial)
  $r = New-Object W+RECT
  [void][W]::GetWindowRect($h, [ref]$r)
  $w = $r.R - $r.L; $hh = $r.B - $r.T
  if ($w -le 0 -or $hh -le 0) { "no window at $t s"; continue }
  $bmp = New-Object System.Drawing.Bitmap $w, $hh
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  # PrintWindow (PW_RENDERFULLCONTENT) copies the window's own content, never
  # whatever other window happens to cover it on screen.
  $hdc = $g.GetHdc()
  [void][W]::PrintWindow($h, $hdc, 2)
  $g.ReleaseHdc($hdc)
  $tag = if ($Serial) { "serial_" } else { "" }
  $bmp.Save((Join-Path $OutDir ("shot_{0}{1}s.png" -f $tag, $t)))
  $g.Dispose(); $bmp.Dispose()
}
