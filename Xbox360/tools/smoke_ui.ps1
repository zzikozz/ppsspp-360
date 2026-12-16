param(
    [string]$Tag = 'ui1',
    [int]$RunSeconds = 45,
    [string]$Captures = '10,25,40',
    [string]$Keys = '',
    [string]$RunDir = ''
)
$ErrorActionPreference = "Continue"
$dir = 'C:\Users\zakar\Desktop\ppsspp-xsdk\Xbox360\build\run-ui'
if ($RunDir -ne '') { $dir = $RunDir }
$exe = 'C:\Users\zakar\Desktop\xsdk_xenia_windows_x64\xsdk_xenia.exe'
$xex = "$dir\PPSSPPXbox360.xex"
$log = "$dir\PPSSPPXbox360.log"
Remove-Item $log -ErrorAction SilentlyContinue
$p = Start-Process -FilePath $exe -ArgumentList "`"$xex`" --exit_on_crash" -WorkingDirectory 'C:\Users\zakar\Desktop\xsdk_xenia_windows_x64' -PassThru
Write-Host "PID=$($p.Id)"
$shell = New-Object -ComObject WScript.Shell
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class KeySend {
    [DllImport("user32.dll")] public static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);
    public const uint KEYEVENTF_KEYUP = 0x0002;
}
"@
function Send-Key([string]$key) {
    $p.Refresh()
    $hwnd = $p.MainWindowHandle
    if ($hwnd -ne [IntPtr]::Zero) {
        $targetPid = 0
        $targetTid = [WinCap]::GetWindowThreadProcessId($hwnd, [ref]$targetPid)
        $curTid = [WinCap]::GetCurrentThreadId()
        [WinCap]::AttachThreadInput($curTid, $targetTid, $true) | Out-Null
        [WinCap]::SetForegroundWindow($hwnd) | Out-Null
        [WinCap]::AttachThreadInput($curTid, $targetTid, $false) | Out-Null
    }
    Start-Sleep -Milliseconds 200
    # Hold the key ~400ms: Xenia polls keyboard state per frame, so the
    # instant down+up tap of SendKeys is usually missed.
    $shift = $key.StartsWith('+')
    $k = $key.TrimStart('+')
    $vk = 0
    switch ($k) {
        '{RIGHT}' { $vk = 0x27 } '{LEFT}' { $vk = 0x25 } '{UP}' { $vk = 0x26 } '{DOWN}' { $vk = 0x28 }
        default {
            if ($k.Length -eq 1) {
                if ($k -eq ';') { $vk = 0xBA } elseif ($k -eq "'") { $vk = 0xDE }
                else { $vk = [int][char]$k.ToUpper() }
            }
        }
    }
    if ($vk -eq 0) { Write-Host "key $key (unmapped, skipped)"; return }
    if ($shift) { [KeySend]::keybd_event(0xA0, 0, 0, [UIntPtr]::Zero) }
    [KeySend]::keybd_event([byte]$vk, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 400
    [KeySend]::keybd_event([byte]$vk, 0, [KeySend]::KEYEVENTF_KEYUP, [UIntPtr]::Zero)
    if ($shift) { [KeySend]::keybd_event(0xA0, 0, [KeySend]::KEYEVENTF_KEYUP, [UIntPtr]::Zero) }
    Write-Host "key $key (held vk=$vk)"
}
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class WinCap {
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint idAttach, uint idAttachTo, bool fAttach);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
    [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
    public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
}
"@
function Capture([string]$name) {
    $p.Refresh()
    $hwnd = $p.MainWindowHandle
    if ($hwnd -ne [IntPtr]::Zero) {
        [WinCap]::SetForegroundWindow($hwnd) | Out-Null
    }
    Start-Sleep -Milliseconds 300
    Add-Type -AssemblyName System.Drawing
    if ($hwnd -ne [IntPtr]::Zero) {
        $rect = New-Object WinCap+RECT
        [WinCap]::GetWindowRect($hwnd, [ref]$rect) | Out-Null
        $x = $rect.Left; $y = $rect.Top; $w = $rect.Right - $rect.Left; $h = $rect.Bottom - $rect.Top
    } else {
        Add-Type -AssemblyName System.Windows.Forms
        $bounds = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        $x = $bounds.X; $y = $bounds.Y; $w = $bounds.Width; $h = $bounds.Height
    }
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen((New-Object System.Drawing.Point($x, $y)), (New-Object System.Drawing.Point(0, 0)), (New-Object System.Drawing.Size($w, $h)))
    $g.Dispose()
    $out = "$dir\${Tag}_$name.png"
    $bmp.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Host "captured $out"
}
$captureTimes = $Captures.Split(',') | ForEach-Object { [int]$_ }
$keyEvents = @()
if ($Keys) {
    foreach ($kv in $Keys.Split(',')) {
        $parts = $kv.Split('=')
        $keyEvents += @{ T = [int]$parts[0]; K = $parts[1] }
    }
}
$start = Get-Date
$doneCaps = @{}
$doneKeys = @{}
while ($true) {
    $t = [int](((Get-Date) - $start).TotalSeconds)
    foreach ($ct in $captureTimes) {
        if (-not $doneCaps.ContainsKey("c$ct") -and $t -ge $ct) { Capture "t$ct"; $doneCaps["c$ct"] = $true }
    }
    foreach ($ke in $keyEvents) {
        if (-not $doneKeys.ContainsKey("k$($ke.T)$($ke.K)") -and $t -ge $ke.T) { Send-Key $ke.K; $doneKeys["k$($ke.T)$($ke.K)"] = $true }
    }
    if ($t -ge $RunSeconds -or $p.HasExited) { break }
    Start-Sleep -Milliseconds 400
}
Start-Sleep -Milliseconds 400
Capture 'final'
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Copy-Item $log "$dir\PPSSPPXbox360.$Tag.log" -Force -ErrorAction SilentlyContinue
Write-Host "log copied to PPSSPPXbox360.$Tag.log"
Write-Host done
