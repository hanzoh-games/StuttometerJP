# Starts the packaged exe once, without administrator rights, and reports what is on the screen.
# Run it only on the invisible desktop (tools\quiet_run.cpp). It never touches the real settings:
# the profile folder is redirected to -ProfileRoot, and a settings file placed there first keeps
# the recordings out of the real "Documents" folder (its location cannot be redirected).
#   quiet_run.exe <output> 60 powershell.exe -NoProfile -ExecutionPolicy Bypass -File check_package.ps1 -Exe <exe> -ProfileRoot <folder> -Shot <png>
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$ProfileRoot,
    [Parameter(Mandatory)][string]$Shot,
    [switch]$SavePcInfo      # press "Save" on the question about the PC information (otherwise the question is closed)
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Text;
public static class Win {
    public delegate bool Cb(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(Cb cb, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr p, Cb cb, IntPtr l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageTimeoutW(IntPtr h, uint m, IntPtr w, StringBuilder l, uint f, uint t, out IntPtr r);
    [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] static extern bool IsIconic(IntPtr h);
    public static void Minimize(IntPtr h) { ShowWindow(h, 6); }
    public static bool Minimized(IntPtr h) { return IsIconic(h); }
    public static void Aware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); }
    public static List<IntPtr> Tops(int pid) {
        var o = new List<IntPtr>();
        EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p); if (p == pid && IsWindowVisible(h)) o.Add(h); return true; }, IntPtr.Zero);
        return o;
    }
    public static List<IntPtr> Kids(IntPtr p) {
        var o = new List<IntPtr>();
        EnumChildWindows(p, (h, l) => { o.Add(h); return true; }, IntPtr.Zero);
        return o;
    }
    public static bool Visible(IntPtr h) { return IsWindowVisible(h); }
    public static string Class(IntPtr h) { var s = new StringBuilder(256); GetClassNameW(h, s, 256); return s.ToString(); }
    public static string Text(IntPtr h) { var s = new StringBuilder(16384); IntPtr r; SendMessageTimeoutW(h, 0x000D, new IntPtr(16384), s, 2, 3000, out r); return s.ToString(); }
    public static List<string> Items(IntPtr h) {
        var o = new List<string>(); IntPtr n, r;
        SendMessageTimeoutW(h, 0x0146, IntPtr.Zero, null, 2, 3000, out n);
        for (int i = 0; i < n.ToInt32(); i++) { var s = new StringBuilder(1024); SendMessageTimeoutW(h, 0x0148, new IntPtr(i), s, 2, 3000, out r); o.Add(s.ToString()); }
        return o;
    }
    public static void Click(IntPtr h) { PostMessageW(h, 0x00F5, IntPtr.Zero, IntPtr.Zero); }
    public static string Size(IntPtr h) { RECT r; GetWindowRect(h, out r); return (r.R - r.L) + "x" + (r.B - r.T); }
    public static void Close(IntPtr h) { PostMessageW(h, 0x0010, IntPtr.Zero, IntPtr.Zero); }
    public static void PressDialogButton(IntPtr h, int id) { PostMessageW(h, 0x0466, new IntPtr(id), IntPtr.Zero); }
    public static void Save(IntPtr h, string path) {
        RECT r; GetWindowRect(h, out r);
        using (var b = new Bitmap(r.R - r.L, r.B - r.T)) {
            using (var g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
            b.Save(path, System.Drawing.Imaging.ImageFormat.Png);
        }
    }
}
'@
[Win]::Aware()
$settingsDir = Join-Path $ProfileRoot 'AppData\Local\Stuttometer'
New-Item -ItemType Directory -Force $settingsDir | Out-Null
$json = @{ language = 'ja'; ui_scale = 1.25; auto_save_mode = 'session_bundle'; auto_save_dir = (Join-Path $ProfileRoot 'Documents\Stuttometer') } | ConvertTo-Json
[IO.File]::WriteAllText((Join-Path $settingsDir 'settings.json'), $json, (New-Object System.Text.UTF8Encoding($false)))

$psi = New-Object System.Diagnostics.ProcessStartInfo $Exe
$psi.UseShellExecute = $false
$psi.WorkingDirectory = $env:SystemRoot          # the lang folder must be found next to the exe, not here
$psi.EnvironmentVariables['__COMPAT_LAYER'] = 'RunAsInvoker'
$psi.EnvironmentVariables['USERPROFILE'] = $ProfileRoot
$psi.EnvironmentVariables['LOCALAPPDATA'] = Join-Path $ProfileRoot 'AppData\Local'
$p = [System.Diagnostics.Process]::Start($psi)
Write-Output "started pid=$($p.Id)"

$main = [IntPtr]::Zero
for ($i = 0; $i -lt 75 -and -not $p.HasExited; $i++) {
    Start-Sleep -Milliseconds 200
    foreach ($h in [Win]::Tops($p.Id)) { if ([Win]::Class($h) -eq 'StuttometerMainWindowClass') { $main = $h } }
    if ($main -ne [IntPtr]::Zero) { break }
}
if ($p.HasExited) { Write-Output "ended early: $($p.ExitCode)"; exit 1 }
Start-Sleep -Milliseconds 1500
$bad = 0
function Show-Window([IntPtr]$h) {
    Write-Output "WINDOW [$([Win]::Class($h))] $([Win]::Size($h)) $([Win]::Text($h))"
    foreach ($c in [Win]::Kids($h)) {
        $t = [Win]::Text($c)
        if ($t -and [Win]::Visible($c)) {
            Write-Output "  $([Win]::Class($c)): $t"
            if ([Win]::Class($c) -eq 'ComboBox') { Write-Output "    items: $([string]::Join(' / ', [Win]::Items($c)))" }
        }
    }
}
function Find-Dialog([int]$processId, [int]$tries) {
    for ($i = 0; $i -lt $tries; $i++) {
        $found = [Win]::Tops($processId) | Where-Object { [Win]::Class($_) -eq '#32770' } | Select-Object -First 1
        if ($found) { return $found }
        Start-Sleep -Milliseconds 200
    }
}
# the message about the save folder appears first, and then the question about the PC information
$infoFile = Join-Path $ProfileRoot 'Documents\Stuttometer\stutto_pc_info.txt'
foreach ($name in 'notice', 'consent') {
    $start = Find-Dialog $p.Id 15
    if (-not $start) { Write-Output "START $name did not appear"; $bad++; continue }
    Start-Sleep -Milliseconds 300
    Show-Window $start
    [Win]::Save($start, ($Shot -replace '\.png$', "_$name.png"))
    if (Test-Path -LiteralPath $infoFile) { Write-Output 'START the PC information was saved before the question was answered'; $bad++ }
    if ($name -eq 'consent' -and $SavePcInfo) { [Win]::PressDialogButton($start, 102) } else { [Win]::Close($start) }
    Start-Sleep -Milliseconds 500
    if ([Win]::Tops($p.Id) -contains $start) { Write-Output "START $name did not close"; $bad++ }
}
if (Find-Dialog $p.Id 1) { Write-Output 'START there is one more message'; $bad++ }
for ($i = 0; $i -lt 40 -and $SavePcInfo -and -not (Test-Path -LiteralPath $infoFile); $i++) { Start-Sleep -Milliseconds 200 }
if ((Test-Path -LiteralPath $infoFile) -ne [bool]$SavePcInfo) { Write-Output "START the PC information file: $(Test-Path -LiteralPath $infoFile)"; $bad++ }
elseif ($SavePcInfo) {
    $info = [IO.File]::ReadAllText($infoFile)
    foreach ($line in $info -split "`r?`n") { Write-Output "INFO $line" }
    foreach ($secret in $env:USERNAME, $env:COMPUTERNAME) { if ($info.ToLowerInvariant().Contains($secret.ToLowerInvariant())) { Write-Output 'INFO the user name or the PC name is in the file'; $bad++ } }
}
Show-Window $main
[Win]::Save($main, $Shot)
$notice = [Win]::Kids($main) | Where-Object { [Win]::Class($_) -like '*Edit*' } | ForEach-Object { [Win]::Text($_) -split "`r?`n" } | Where-Object { $_ -match '^\s*\[(LANGUAGE|\u8A00\u8A9E)\]' }
foreach ($line in $notice) { Write-Output "NOTICE $($line.Trim())"; $bad++ }

# open the settings window (the first button of the main window) and close it without saving
$button = [Win]::Kids($main) | Where-Object { [Win]::Class($_) -eq 'Button' } | Select-Object -First 1
[Win]::Click($button)
$dialog = [IntPtr]::Zero
for ($i = 0; $i -lt 25 -and $dialog -eq [IntPtr]::Zero; $i++) {
    Start-Sleep -Milliseconds 200
    foreach ($h in [Win]::Tops($p.Id)) { if ($h -ne $main -and [Win]::Class($h) -notlike 'UAC*') { $dialog = $h } }
}
if ($dialog -eq [IntPtr]::Zero) { Write-Output 'the settings window did not open'; $bad++ }
else {
    Start-Sleep -Milliseconds 500
    Show-Window $dialog
    [Win]::Save($dialog, ($Shot -replace '\.png$', '_settings.png'))
    [Win]::Close($dialog)
    Start-Sleep -Milliseconds 500
}
$p.Refresh()
Write-Output "memory MB: $([math]::Round($p.WorkingSet64 / 1MB, 1))"

# only one can run: the second one must end by itself, and the first window must come back
foreach ($minimized in $false, $true) {
    if ($minimized) { [Win]::Minimize($main); Start-Sleep -Milliseconds 300 }
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    $second = [System.Diagnostics.Process]::Start($psi)
    if (-not $second.WaitForExit(8000)) { Write-Output 'SECOND did not end'; $bad++; $second.Kill() }
    elseif ($second.ExitCode -ne 0) { Write-Output "SECOND exit=$($second.ExitCode)"; $bad++ }
    elseif ($p.HasExited -or -not [Win]::Visible($main) -or [Win]::Minimized($main)) { Write-Output 'SECOND the first window did not come back'; $bad++ }
    else { Write-Output "second start (first minimized: $minimized): ended by itself after $($clock.ElapsedMilliseconds) ms" }
}

# close it and start it again at once: the new one waits for the old one, and then opens as usual
if ($main -ne [IntPtr]::Zero) { [Win]::Close($main) }
$again = [System.Diagnostics.Process]::Start($psi)
if ($p.WaitForExit(10000)) { Write-Output "closed, exit=$($p.ExitCode)" } else { Write-Output 'did not close'; $p.Kill(); $again.Kill(); exit 1 }
$next = [IntPtr]::Zero
for ($i = 0; $i -lt 60 -and $next -eq [IntPtr]::Zero -and -not $again.HasExited; $i++) {
    Start-Sleep -Milliseconds 200
    foreach ($h in [Win]::Tops($again.Id)) { if ([Win]::Class($h) -eq 'StuttometerMainWindowClass') { $next = $h } }
}
if ($next -eq [IntPtr]::Zero) { Write-Output 'AGAIN did not open'; $bad++; if (-not $again.HasExited) { $again.Kill() } }
else {
    # the message about the save folder appears every time, but the question about the PC information is asked only once
    $messages = 0
    while ($messages -lt 4 -and ($h = Find-Dialog $again.Id 6)) { $messages++; [Win]::Close($h); Start-Sleep -Milliseconds 500 }
    if ($messages -ne 1) { Write-Output "AGAIN messages at the second start: $messages"; $bad++ }
    [Win]::Close($next)
    if ($again.WaitForExit(10000)) { Write-Output "started again right after closing, exit=$($again.ExitCode)" } else { Write-Output 'AGAIN did not close'; $bad++; $again.Kill() }
}
Get-ChildItem $ProfileRoot -Recurse -File | ForEach-Object { Write-Output "file $($_.FullName.Substring($ProfileRoot.Length)) $($_.Length)" }
Write-Output "problems: $bad"
exit $bad
