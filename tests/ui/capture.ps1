param(
    [Parameter(Mandatory)][string]$Path,
    [ValidateSet('Local', 'Cloud')][string]$Workspace,
    [string]$Portable,
    [switch]$Browser
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (!$Portable) { $Portable = Join-Path $root '.local/test-host-foobox-demo' }
$Portable = (Resolve-Path -LiteralPath $Portable).Path
if (!$Portable.StartsWith((Join-Path $root '.local') + '\', [StringComparison]::OrdinalIgnoreCase) -or
    !(Test-Path -LiteralPath (Join-Path $Portable 'portable_mode_enabled') -PathType Leaf)) {
    throw 'Select an isolated portable host under the project .local directory.'
}
$testHost = Join-Path $Portable 'foobar2000.exe'
$players = @(Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object Path -eq $testHost)
if ($players.Count -ne 1) { throw 'Run the sanitized foobox demo host before capturing.' }

Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Drawing
$type = [System.Windows.Automation.AutomationElement]
$owner = [System.Windows.Automation.PropertyCondition]::new($type::ProcessIdProperty, $players[0].Id)
$windows = $type::RootElement.FindAll([System.Windows.Automation.TreeScope]::Children, $owner)
$main = $windows | Where-Object Current | Where-Object { $_.Current.ClassName -eq '{97E27FAA-C0B3-4b8e-A693-ED7881E99FC1}' }
if (!$main) { throw 'Could not locate the demo host window.' }

if (-not ('FooboxWindowCapture' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class FooboxWindowCapture {
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)]
    public struct Point { public int X, Y; }
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out Rect bounds);
    [DllImport("user32.dll")]
    public static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
    [DllImport("user32.dll")]
    public static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")]
    public static extern bool ScreenToClient(IntPtr window, ref Point point);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")]
    public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")]
    public static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")]
    public static extern void mouse_event(uint flags, uint x, uint y, uint data, IntPtr extra);
}
'@
}

$window = [IntPtr]$main.Current.NativeWindowHandle
$bounds = [FooboxWindowCapture+Rect]::new()
if (![FooboxWindowCapture]::GetWindowRect($window, [ref]$bounds)) { throw 'Could not get demo window bounds.' }
if ($Workspace -or $Browser) {
    if (![FooboxWindowCapture]::SetForegroundWindow($window)) { throw 'Could not activate demo window.' }
    Start-Sleep -Milliseconds 100
    if ([FooboxWindowCapture]::GetForegroundWindow() -ne $window) { throw 'Demo is not the foreground window.' }
    $point = [FooboxWindowCapture+Point]::new()
    $x = if ($Browser) { 110 } elseif ($Workspace -eq 'Local') { 72 } else { 205 }
    $point.X = $bounds.Left + $x
    $point.Y = $bounds.Top + 105
    $target = [FooboxWindowCapture]::WindowFromPoint($point)
    [uint32]$targetPid = 0
    [FooboxWindowCapture]::GetWindowThreadProcessId($target, [ref]$targetPid) | Out-Null
    if ($targetPid -ne $players[0].Id -or ![FooboxWindowCapture]::ScreenToClient($target, [ref]$point)) {
        throw 'Workspace switch is not on the expected test player window.'
    }
    $savedPointer = [FooboxWindowCapture+Point]::new()
    [FooboxWindowCapture]::GetCursorPos([ref]$savedPointer) | Out-Null
    try {
        if (![FooboxWindowCapture]::SetCursorPos($bounds.Left + $x, $bounds.Top + 105)) {
            throw 'Could not position the workspace test pointer.'
        }
        [FooboxWindowCapture]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
        [FooboxWindowCapture]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    } finally {
        [FooboxWindowCapture]::SetCursorPos($savedPointer.X, $savedPointer.Y) | Out-Null
    }
    Start-Sleep -Milliseconds 400
}
$bitmap = [System.Drawing.Bitmap]::new(($bounds.Right - $bounds.Left), ($bounds.Bottom - $bounds.Top))
try {
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    try {
        $dc = $graphics.GetHdc()
        try {
            if (![FooboxWindowCapture]::PrintWindow($window, $dc, 2)) { throw 'Could not capture demo window.' }
        } finally {
            $graphics.ReleaseHdc($dc)
        }
    } finally {
        $graphics.Dispose()
    }
    $destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
    $bitmap.Save($destination, [System.Drawing.Imaging.ImageFormat]::Png)
} finally {
    $bitmap.Dispose()
}
