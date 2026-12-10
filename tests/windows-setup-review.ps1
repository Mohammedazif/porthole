param(
    [Parameter(Mandatory)] [string] $Installer,
    [Parameter(Mandatory)] [string] $OutputDirectory
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
if (!('SetupReview' -as [type])) {
    Add-Type @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

public sealed class SetupReview {
    private readonly Process owner;

    public SetupReview(Process owner) {
        this.owner = owner;
    }

    private delegate bool WindowVisitor(IntPtr window, IntPtr context);
    [DllImport("user32.dll")]
    private static extern bool EnumWindows(WindowVisitor visitor, IntPtr context);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    private static extern int GetWindowText(IntPtr window, StringBuilder text, int capacity);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    private static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr capacity, StringBuilder text);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    private static extern int GetClassName(IntPtr window, StringBuilder name, int capacity);
    [DllImport("user32.dll")]
    private static extern bool EnumChildWindows(IntPtr window, WindowVisitor visitor, IntPtr context);
    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")]
    private static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
    [DllImport("user32.dll")]
    private static extern bool PostMessage(IntPtr window, uint message, IntPtr param, IntPtr value);
    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr window);
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }

    public static uint WindowProcess(IntPtr window) {
        uint id;
        return GetWindowThreadProcessId(window, out id) != 0 ? id : 0;
    }

    public static IntPtr[] FindWizardWindows() {
        var matches = new List<IntPtr>();
        EnumWindows((window, _) => {
            if (!IsWindowVisible(window)) return true;
            var text = new StringBuilder(256);
            GetClassName(window, text, text.Capacity);
            if (text.ToString() != "TWizardForm") return true;
            GetWindowText(window, text, text.Capacity);
            if (text.ToString().StartsWith("Setup - Porthole", StringComparison.Ordinal))
                matches.Add(window);
            return true;
        }, IntPtr.Zero);
        return matches.ToArray();
    }

    public bool OwnsWindow(IntPtr window) {
        return !owner.HasExited && WindowProcess(window) == owner.Id;
    }

    public IntPtr FindVisible(IntPtr parent, string className, string caption) {
        if (!OwnsWindow(parent)) return IntPtr.Zero;
        IntPtr match = IntPtr.Zero;
        EnumChildWindows(parent, (window, _) => {
            if (!OwnsWindow(window) || !IsWindowVisible(window)) return true;
            var text = new StringBuilder(256);
            GetClassName(window, text, text.Capacity);
            if (text.ToString() != className) return true;
            if (caption != null) {
                SendMessage(window, 0x000D, (IntPtr)text.Capacity, text);
                if (!text.ToString().Replace("&","").StartsWith(caption)) return true;
            }
            match = window;
            return false;
        }, IntPtr.Zero);
        return match;
    }

    public string ReadText(IntPtr window) {
        if (!OwnsWindow(window))
            throw new InvalidOperationException("Setup control is no longer owned by this run");
        var text = new StringBuilder(4096);
        SendMessage(window, 0x000D, (IntPtr)text.Capacity, text);
        return text.ToString();
    }

    public bool Click(IntPtr button) {
        return OwnsWindow(button) && PostMessage(button, 0x00F5, IntPtr.Zero, IntPtr.Zero);
    }

    public bool Measure(IntPtr window, out Rect rect) {
        rect = new Rect();
        return OwnsWindow(window) && GetWindowRect(window, out rect);
    }

    public bool Capture(IntPtr window, IntPtr dc) {
        return OwnsWindow(window) && PrintWindow(window, dc, 2);
    }

    public void BringForward(IntPtr window) {
        if (OwnsWindow(window)) SetForegroundWindow(window);
    }
}
'@
}

function Save-WizardImage([SetupReview] $Review, [IntPtr] $Window, [string] $File) {
    $rect = [SetupReview+Rect]::new()
    if (!$Review.Measure($Window, [ref]$rect)) { throw 'Cannot measure Setup' }
    $bitmap = [System.Drawing.Bitmap]::new(($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top))
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    try {
        $dc = $graphics.GetHdc()
        try {
            if (!$Review.Capture($Window, $dc)) { throw 'Cannot capture Setup' }
        } finally {
            $graphics.ReleaseHdc($dc)
        }
        $bitmap.Save($File, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally {
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

$OutputDirectory = (New-Item -ItemType Directory -Force $OutputDirectory).FullName
$destination = Join-Path $env:RUNNER_TEMP ('Porthole wizard ' + [Guid]::NewGuid())
$directoryArgument = '/DIR="{0}"' -f $destination
$process = Start-Process -FilePath (Resolve-Path -LiteralPath $Installer).Path -ArgumentList @(
    '/NORESTART', $directoryArgument
) -PassThru
$wizardProcess = $null
try {
    # Inno Setup's loader can host the wizard in a separate, elevated process.
    # It forwards the full command tail, including this run's unique destination.
    $argumentPattern = '(?:^|\s)' + [Regex]::Escape($directoryArgument) + '(?:\s|$)'
    $started = $process.StartTime
    $session = $process.SessionId
    [void]$process.Handle
    $wizard = [IntPtr]::Zero
    for ($attempt = 0; $attempt -lt 100 -and $wizard -eq [IntPtr]::Zero; $attempt++) {
        if ($process.HasExited) { throw 'Setup exited before exposing its wizard' }
        foreach ($window in [SetupReview]::FindWizardWindows()) {
            $ownerId = [SetupReview]::WindowProcess($window)
            if ($ownerId -eq 0) { continue }
            if ($ownerId -eq $process.Id) {
                $review = [SetupReview]::new($process)
                if (!$review.OwnsWindow($window)) { continue }
            } else {
                $record = Get-CimInstance -ClassName Win32_Process -Filter "ProcessId = $ownerId"
                if (!$record -or $record.SessionId -ne $session -or $record.CreationDate -lt $started -or
                    $record.CommandLine -notmatch $argumentPattern) { continue }
                $candidate = Get-Process -Id $ownerId -ErrorAction SilentlyContinue
                if (!$candidate) { continue }
                try {
                    # Hold the real process handle for subsequent checks and teardown.
                    [void]$candidate.Handle
                    $review = [SetupReview]::new($candidate)
                    if (!$review.OwnsWindow($window)) { continue }
                    $wizardProcess = $candidate
                } catch [System.InvalidOperationException] {
                    if (!$candidate.HasExited) { throw }
                    continue
                } finally {
                    if (!$wizardProcess) { $candidate.Dispose() }
                }
            }
            $wizard = $window
            break
        }
        if ($wizard -eq [IntPtr]::Zero) { Start-Sleep -Milliseconds 100 }
    }
    if ($wizard -eq [IntPtr]::Zero) { throw 'The Windows runner did not expose the window for this Setup run' }
    Start-Sleep -Milliseconds 300
    Save-WizardImage $review $wizard (Join-Path $OutputDirectory 'setup-destination.png')
    $review.BringForward($wizard)
    for ($page = 0; $page -lt 3; $page++) {
        $startup = $review.FindVisible($wizard, 'TBitmapButton', 'Start Porthole at sign-in for all users')
        if ($startup -ne [IntPtr]::Zero) {
            if (!$review.ReadText($startup).EndsWith(': Off') -or
                $review.FindVisible($wizard, 'TBitmapButton', 'Allow connections on private networks') -ne [IntPtr]::Zero) {
                throw 'Incorrect initial installer options'
            }
            Save-WizardImage $review $wizard (Join-Path $OutputDirectory 'setup-options.png')
            if (!$review.Click($startup)) {
                throw 'Could not toggle the installer options'
            }
            Start-Sleep -Milliseconds 300
            if (!$review.ReadText($startup).EndsWith(': On')) {
                throw 'The installer switches did not update'
            }
            Save-WizardImage $review $wizard (Join-Path $OutputDirectory 'setup-options-selected.png')
            $next = $review.FindVisible($wizard, 'TNewButton', 'Next')
            if ($next -eq [IntPtr]::Zero) { throw 'Cannot review the selected options' }
            if (!$review.Click($next)) { throw 'Could not advance the Setup wizard' }
            Start-Sleep -Milliseconds 650
            $ready = $review.FindVisible($wizard, 'TNewMemo', $null)
            if ($ready -eq [IntPtr]::Zero) { throw 'Cannot read the install summary' }
            $summary = $review.ReadText($ready)
            if ($summary -match 'Allow connections on private networks' -or
                $summary -notmatch 'Start Porthole at sign-in for all users') {
                throw 'The install summary did not match the selected options'
            }
            Save-WizardImage $review $wizard (Join-Path $OutputDirectory 'setup-ready.png')
            $install = $review.FindVisible($wizard, 'TNewButton', 'Install')
            if ($install -eq [IntPtr]::Zero -or !$review.Click($install)) {
                throw 'Could not start the wizard installation'
            }
            $launch = [IntPtr]::Zero
            for ($attempt = 0; $attempt -lt 120 -and $launch -eq [IntPtr]::Zero; $attempt++) {
                Start-Sleep -Milliseconds 250
                $launch = $review.FindVisible($wizard, 'TBitmapButton', 'Open Porthole')
            }
            if ($launch -eq [IntPtr]::Zero -or !$review.ReadText($launch).EndsWith(': On')) {
                throw 'Finish did not show the launch switch with the correct default'
            }
            Save-WizardImage $review $wizard (Join-Path $OutputDirectory 'setup-finished.png')
            if (!$review.Click($launch)) { throw 'Could not toggle the launch switch' }
            Start-Sleep -Milliseconds 300
            if (!$review.ReadText($launch).EndsWith(': Off')) {
                throw 'Finish did not update the launch switch'
            }
            Save-WizardImage $review $wizard (Join-Path $OutputDirectory 'setup-finished-launch-off.png')
            $finish = $review.FindVisible($wizard, 'TNewButton', 'Finish')
            if ($finish -eq [IntPtr]::Zero -or !$review.Click($finish) -or !$process.WaitForExit(10000)) {
                throw 'Setup did not exit after Finish'
            }
            $installedApp = Join-Path $destination 'porthole.exe'
            $launched = Get-CimInstance -ClassName Win32_Process -Filter "Name = 'porthole.exe'" |
                Where-Object { $_.ExecutablePath -eq $installedApp }
            if ($process.ExitCode -ne 0 -or $launched) {
                throw 'Setup failed or opened Porthole despite the switch being off'
            }
            return
        }
        $next = $review.FindVisible($wizard, 'TNewButton', 'Next')
        if ($next -eq [IntPtr]::Zero) { throw 'Setup could not advance to Installation options' }
        if (!$review.Click($next)) { throw 'Could not advance the Setup wizard' }
        Start-Sleep -Milliseconds 650
    }
    throw 'Setup did not display Installation options'
} finally {
    foreach ($owned in @($wizardProcess, $process)) {
        if (!$owned) { continue }
        try {
            if (!$owned.HasExited) {
                $owned.Kill()
                if (!$owned.WaitForExit(10000)) { throw 'Could not stop this Setup run' }
            }
        } catch [System.InvalidOperationException] {
            if (!$owned.HasExited) { throw }
        } finally {
            $owned.Dispose()
        }
    }
    $uninstaller = Get-ChildItem -LiteralPath $destination -Filter 'unins*.exe' -ErrorAction SilentlyContinue
    if ($uninstaller) {
        $removed = Start-Process -FilePath $uninstaller.FullName -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART' -PassThru -Wait
        if ($removed.ExitCode -ne 0) { throw 'Could not uninstall the visual review installation' }
    }
}
