Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

# SAFE: never kill foreign Azahar instances. Deprecated — use capture_wd.ps1.
$existing = Get-Process -Name azahar -ErrorAction SilentlyContinue
if ($existing) {
    Write-Output "SKIP: Azahar already running (PID(s): $($existing.Id -join ', ')). Not touching it."
    exit 0
}

$proc = Start-Process -FilePath 'C:\Program Files\Azahar\azahar.exe' -ArgumentList '"C:\WaterDemo\WaterDemo.3dsx"' -PassThru
Start-Sleep -Seconds 10

$src = @"
using System;
using System.Runtime.InteropServices;
public class Win32 {
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndAfter, int X, int Y, int W, int H, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr hWnd);
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
}
"@
Add-Type -TypeDefinition $src

$proc.Refresh()
$hwnd = $proc.MainWindowHandle
Write-Output "HWND: $hwnd"

if ($hwnd -ne [IntPtr]::Zero) {
    # Force window to top and foreground
    [Win32]::ShowWindow($hwnd, 9)  # SW_RESTORE
    [Win32]::BringWindowToTop($hwnd)
    [Win32]::SetWindowPos($hwnd, [IntPtr]::new(-1), 0, 0, 0, 0, 0x0003 -bor 0x0040)  # TOPMOST|NOMOVE|NOSIZE|SHOWWINDOW
    Start-Sleep -Milliseconds 300
    [Win32]::SetForegroundWindow($hwnd)
    Start-Sleep -Milliseconds 300

    # Get window position
    $r = New-Object Win32+RECT
    [Win32]::GetWindowRect($hwnd, [ref]$r) | Out-Null
    $width = $r.Right - $r.Left
    $height = $r.Bottom - $r.Top
    Write-Output "Window: ${width}x${height} at ($($r.Left),$($r.Top))"

    # Click on the window to ensure it has focus
    $centerX = $r.Left + $width / 2
    $centerY = $r.Top + $height / 2
    [System.Windows.Forms.Cursor]::Position = New-Object System.Drawing.Point($centerX, $centerY)
    Start-Sleep -Milliseconds 200
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public class MouseClick {
    [DllImport("user32.dll")] public static extern void mouse_event(uint dwFlags, uint dx, uint dy, uint dwData, IntPtr dwExtraInfo);
    public static void LeftClick(int x, int y) {
        System.Windows.Forms.Cursor.Position = new System.Drawing.Point(x, y);
        mouse_event(0x0002, 0, 0, 0, IntPtr.Zero); // MOUSEEVENTF_LEFTDOWN
        mouse_event(0x0004, 0, 0, 0, IntPtr.Zero); // MOUSEEVENTF_LEFTUP
    }
}
'@ -ReferencedAssemblies System.Windows.Forms,System.Drawing
    [MouseClick]::LeftClick($centerX, $centerY)
    Start-Sleep -Milliseconds 1500

    # Now capture
    [Win32]::GetWindowRect($hwnd, [ref]$r) | Out-Null
    $width = $r.Right - $r.Left
    $height = $r.Bottom - $r.Top

    if ($width -gt 0 -and $height -gt 0) {
        $bmp = New-Object System.Drawing.Bitmap($width, $height)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $size = New-Object System.Drawing.Size($width, $height)
        $g.CopyFromScreen($r.Left, $r.Top, 0, 0, $size)
        $bmp.Save('C:\WaterDemo\shot_auto.png', [System.Drawing.Imaging.ImageFormat]::Png)
        $g.Dispose(); $bmp.Dispose()
        Write-Output "CAPTURED window ${width}x${height}"
    }
}

Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
