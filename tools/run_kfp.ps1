# Runs the ReXGlue build of KFP in a 1280x720 window for a fixed time, saves screenshots of
# its window (build\\wincap.exe, so other windows on top don't matter) and stops the process it
# started. Logs, saves and caches go to build\kfprun.
#   powershell -File tools\run_kfp.ps1 [-Seconds 40] [-Shots 10,20,30] [-Config RelWithDebInfo] [-Extra '--gpu.driver=vulkan']
param(
    [int]$Seconds = 40,
    [int[]]$Shots = @(10, 20, 30),
    [string]$Config = "RelWithDebInfo",
    [string]$Extra = "",
    [switch]$Offscreen,     # move the window off-screen (screenshots then show only grey: the
                            # swapchain is not composed off-screen, so use it only for log runs)
    [int]$SampleAt = 0      # when > 0: sample all thread stacks at this second into stacks.txt
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "out\build\win-amd64-llvm-mingw\$Config\kfp.exe"
$run = Join-Path $root "build\kfprun"
New-Item -ItemType Directory -Force $run | Out-Null

$wincap = Join-Path $root "build\wincap.exe"   # tools\wincap: Windows Graphics Capture, sees covered windows

# Never take focus or input from whatever the user is doing: SDL shows and raises the window
# without activating it (a window that is never active gets no mouse or keyboard input).
# With -Offscreen it is also moved off-screen and to the bottom of the z-order. It is never
# minimized, because Windows Graphics Capture gets no frames from minimized windows.
$env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN = "0"
$env:SDL_WINDOW_ACTIVATE_WHEN_RAISED = "0"
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class KfpWin {
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
}
"@

$args = @("--title.game_root=$root\game", "--app.root=$run", "--ui.fullscreen=false", "--apu.mute_unfocused=true",
          "--ui.window_width=1280", "--ui.window_height=720", "--gpu.driver=vulkan") + ($Extra -split ' ' | Where-Object { $_ })
$p = Start-Process -FilePath $exe -ArgumentList $args -WorkingDirectory $run -PassThru `
     -RedirectStandardOutput "$run\stdout.txt" -RedirectStandardError "$run\stderr.txt"
Write-Output "started pid $($p.Id)"

$t0 = Get-Date
# hide the window away as soon as it appears (poll fast; SWP_NOACTIVATE|SWP_NOSIZE = 0x11)
while ($Offscreen -and -not $p.HasExited -and ((Get-Date) - $t0).TotalSeconds -lt 30) {
    $p.Refresh()
    if ($p.MainWindowHandle -ne [IntPtr]::Zero) {
        [void][KfpWin]::SetWindowPos($p.MainWindowHandle, [IntPtr]1, -20000, -20000, 0, 0, 0x11)
        Write-Output ("window moved off-screen after {0:N2}s" -f ((Get-Date) - $t0).TotalSeconds)
        break
    }
    Start-Sleep -Milliseconds 20
}
foreach ($s in ($Shots | Sort-Object)) {
    while (((Get-Date) - $t0).TotalSeconds -lt $s) {
        if ($p.HasExited) { break }
        Start-Sleep -Milliseconds 250
    }
    if ($p.HasExited) { Write-Output "exited early with code $($p.ExitCode) at $([int]((Get-Date)-$t0).TotalSeconds)s"; break }
    $p.Refresh()
    $h = $p.MainWindowHandle
    if ($h -eq [IntPtr]::Zero) { Write-Output "t=${s}s: no window yet"; continue }
    $file = Join-Path $run ("shot_{0:D3}s.png" -f $s)
    & $wincap ([int64]$h) $file | Out-Null
    Write-Output ("t=${s}s: cpu {0:N1}s threads {1} | $file" -f $p.TotalProcessorTime.TotalSeconds, $p.Threads.Count)
}
if ($SampleAt -gt 0) {
    while (-not $p.HasExited -and ((Get-Date) - $t0).TotalSeconds -lt $SampleAt) { Start-Sleep -Milliseconds 250 }
    if (-not $p.HasExited) {
        & (Join-Path $root "build\stacksample.exe") $p.Id 20 100 40 > "$run\stacks.txt"
        Write-Output "stacks sampled at ${SampleAt}s -> $run\stacks.txt"
    }
}
while (-not $p.HasExited -and ((Get-Date) - $t0).TotalSeconds -lt $Seconds) { Start-Sleep -Milliseconds 250 }
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; Write-Output "stopped pid $($p.Id) after $Seconds s" }
