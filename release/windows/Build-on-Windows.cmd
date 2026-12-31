@echo off
rem Builds the PS Vita port of Star Wars Episode I: Racer from your own copy of the game. Double-click this file.
rem It sets up Ubuntu under WSL 2 if needed, downloads the source from GitHub and starts release/build_all.sh there.
rem Everything below the marker line is PowerShell. You can start the file again at any time: what is set up already is not done twice.
setlocal
title Star Wars Episode I: Racer for PS Vita
set "RACER_START=%~f0"
powershell.exe -NoProfile -Command "$t = [IO.File]::ReadAllText($env:RACER_START); & ([scriptblock]::Create($t.Substring($t.IndexOf('#POWERSHELL' + '#'))))"
echo.
pause
exit /b
#POWERSHELL#
$ErrorActionPreference = 'Stop'
$source = 'https://github.com/bytesilence/sw-racer-vita.git'
$folder = 'sw-racer-vita'
$distro = 'Ubuntu'
$names = 'Ubuntu\S*'
# For tests: another source, another folder in Ubuntu, a second Ubuntu beside the first.
if ($env:RACER_SOURCE) { $source = $env:RACER_SOURCE }
if ($env:RACER_FOLDER) { $folder = $env:RACER_FOLDER }
if ($env:RACER_DISTRO) { $distro = $env:RACER_DISTRO; $names = [regex]::Escape($distro) }

function Say([string]$text) { Write-Host ''; Write-Host "== $text" -ForegroundColor Cyan }
function Leave([string]$text) { Write-Host ''; Write-Host $text -ForegroundColor Yellow; exit 1 }
function Confirm-Step([string]$question) {
    $answer = Read-Host "$question [Y/n]"
    if ($answer -and $answer -notmatch '^\s*[yYjJ]') { Leave 'Stopped. Start this file again when you are ready.' }
}

# Output of wsl.exe as text. Older versions write UTF-16, which leaves a zero after every letter.
$env:WSL_UTF8 = '1'
function Read-Wsl([string[]]$arguments) {
    $ErrorActionPreference = 'Continue'
    $lines = & wsl.exe @arguments 2>&1 | ForEach-Object { "$_" -replace "`0", '' }
    return ($lines -join "`n")
}

# The installed Ubuntu with its WSL version: one with version 2 if there are several, then the default one. The columns are the same in
# every language.
function Get-Ubuntu {
    $found = @()
    foreach ($line in (Read-Wsl @('--list', '--verbose')) -split "[`r`n]+") {
        if ($line -match "^\s*(\*?)\s*($names)\s+\S.*?\s+([12])\s*$") {
            $found += New-Object PSObject -Property @{ First = ($Matches[1] -eq '*'); Name = $Matches[2]; Version = [int]$Matches[3] }
        }
    }
    return ($found | Sort-Object Version, First -Descending | Select-Object -First 1)
}

# A click into the window would pause it (QuickEdit), and the PC must not go to sleep during the build.
try {
    Add-Type -Namespace Racer -Name Native -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern IntPtr GetStdHandle(int handle);
[DllImport("kernel32.dll")] public static extern bool GetConsoleMode(IntPtr handle, out uint mode);
[DllImport("kernel32.dll")] public static extern bool SetConsoleMode(IntPtr handle, uint mode);
[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint state);
'@
    $keyboard = [Racer.Native]::GetStdHandle(-10)
    $mode = [uint32]0
    if ([Racer.Native]::GetConsoleMode($keyboard, [ref]$mode)) {
        [void][Racer.Native]::SetConsoleMode($keyboard, (($mode -bor 0x80) -band (-bnot 0x40)))
    }
    [void][Racer.Native]::SetThreadExecutionState([uint32]2147483649)  # continuous, system required
} catch {
    Write-Host 'Please do not click into this window while it works: a click pauses it, Esc continues.'
}

Write-Host 'This builds the PS Vita version from your own copy of the game (GOG).'
Write-Host 'The first time takes about an hour, an update not much less, most of it waiting. Plug in a laptop and leave the lid open.'

# 1. Windows and Ubuntu ----------------------------------------------------------------------------------------------
Say 'Checking Windows'
$build = [Environment]::OSVersion.Version.Build
if ($build -lt 19041 -or -not [Environment]::Is64BitOperatingSystem) {
    Leave "This needs a 64-bit Windows 10 version 2004 (build 19041) or newer. This is build $build."
}
$free = [math]::Floor((New-Object IO.DriveInfo $env:SystemDrive).AvailableFreeSpace / 1GB)
if ($free -lt 10) { Leave "Drive $env:SystemDrive has only $free GB free. Please make room for at least 10 GB." }

$ubuntu = Get-Ubuntu
if (-not $ubuntu) {
    $computer = Get-CimInstance Win32_ComputerSystem
    $processor = @(Get-CimInstance Win32_Processor)[0]
    if (-not $computer.HypervisorPresent -and -not $processor.VirtualizationFirmwareEnabled) {
        Leave ("Virtualization is turned off on this PC. Turn it on in the BIOS or UEFI settings (often called Intel VT-x, " +
            "Virtualization Technology, AMD-V or SVM), then start this file again.")
    }
    Say 'Installing Ubuntu'
    Write-Host 'The build runs in Ubuntu, a Linux system that Windows can install by itself (WSL 2). It is not installed yet.'
    Write-Host 'The download takes a few minutes. Windows may ask for permission.'
    Confirm-Step 'Install Ubuntu now?'
    # First in this window and for this Windows account. Older versions of WSL only do it as administrator, in a second window that
    # stays open if something goes wrong.
    & wsl.exe --install -d $distro --no-launch
    $ubuntu = Get-Ubuntu
    if (-not $ubuntu) {
        Write-Host 'Trying again as administrator.'
        try {
            Start-Process cmd.exe -ArgumentList '/c', "wsl.exe --install -d $distro --no-launch || pause" -Verb RunAs -Wait
        } catch { Leave 'Windows did not get the permission, so Ubuntu was not installed. Start this file again to retry.' }
        $ubuntu = Get-Ubuntu
    }
    if (-not $ubuntu -and (Get-Command ubuntu.exe -ErrorAction SilentlyContinue)) {
        # Older versions of WSL only download the app; this sets it up without asking for a user name.
        & ubuntu.exe install --root
        $ubuntu = Get-Ubuntu
    }
    if (-not $ubuntu) {
        Leave ("Please restart the PC now, then start this file again. Windows finishes the installation during the restart.`n" +
            "If you see this message again after the restart, open PowerShell and run`n" +
            "  wsl --install -d $distro`n" +
            "It shows what is missing. Use the Windows account that you build with: Ubuntu belongs to the account that installs it.")
    }
}

if ($ubuntu.Version -ne 2) {
    Say "Converting $($ubuntu.Name) to WSL 2"
    Write-Host 'Docker needs version 2. This can take ten minutes and shows almost nothing while it works.'
    Confirm-Step 'Convert it now?'
    try { Start-Process wsl.exe -ArgumentList '--update' -Verb RunAs -Wait } catch { Write-Host 'WSL was not updated.' }
    & wsl.exe --set-version $ubuntu.Name 2
    $ubuntu = Get-Ubuntu
    if (-not $ubuntu -or $ubuntu.Version -ne 2) {
        Leave 'Ubuntu still runs under WSL 1. Please restart the PC and start this file again.'
    }
}

$kernel = Read-Wsl @('-d', $ubuntu.Name, '-e', 'uname', '-r')
if ($LASTEXITCODE -ne 0) {
    Leave ("$($ubuntu.Name) does not start:`n$kernel`n" +
        "Restart the PC and try again. With the code 0x80370102, turn on virtualization in the BIOS or UEFI settings.")
}
Write-Host "$($ubuntu.Name) is ready."

# 2. Source and build --------------------------------------------------------------------------------------------------
# An Ubuntu without a user of its own (installed above) builds as root in /opt, which stays readable if somebody adds a user later.
Say 'Getting the source and starting the build'
$as = @()
$base = '~'
$user = (Read-Wsl @('-d', $ubuntu.Name, '-e', 'id', '-u')).Trim()
[void](Read-Wsl @('-d', $ubuntu.Name, '-e', 'test', '-d', "/opt/$folder/.git"))
if ($user -eq '0' -or $LASTEXITCODE -eq 0) {
    $as = @('-u', 'root')
    $base = '/opt'
}
# For bash. Every line is a complete command, and there are no double quotes: Windows PowerShell does not pass them on.
$steps = @'
stop() { echo; echo $*; exit 10; }
other() { u=; [ $(id -u) = 0 ] && u=1; stop The folder $PWD/FOLDER in Ubuntu $*. To keep it under another name, run this line in PowerShell, then start this file again: wsl -d $WSL_DISTRO_NAME ${u:+-u root} -e mv $PWD/FOLDER $PWD/FOLDER-old; }
if ! command -v git >/dev/null; then s=; [ $(id -u) = 0 ] || s=sudo; $s apt-get update && $s apt-get install -y git || stop Git could not be installed.; fi
cd BASE || exit 10
if [ -d FOLDER/.git ]; then from=$(git -C FOLDER remote get-url origin); [ ${from%.git}.git = SOURCE ] || other comes from another place, $from; elif [ -e FOLDER ]; then other is not a copy of the source; fi
if [ -d FOLDER ]; then git -C FOLDER pull --ff-only || echo The source could not be updated. This builds the version that is already here.; else git clone SOURCE FOLDER || stop The source could not be downloaded. Please check the internet connection.; fi
cd FOLDER || exit 10
CHECK_ONLY=ONLY sh release/build_all.sh
'@
$steps = $steps.Replace('BASE', $base).Replace('FOLDER', $folder).Replace('SOURCE', $source).Replace('=ONLY', "=$env:CHECK_ONLY")
$steps = ($steps -split '\r?\n') -join '; '
& wsl.exe -d $ubuntu.Name @as -e bash -lc $steps
if ($LASTEXITCODE -eq 10) { Leave 'Nothing was built.' }
if ($LASTEXITCODE -ne 0) {
    Leave ("The build stopped, the reason is in the messages above. After fixing it, start this file again.`n" +
        "For a bug report, please add these messages and, if it exists, the log in Ubuntu: $base/$folder/build/vpk/build_all.log")
}
if ($env:CHECK_ONLY -eq '1') { Write-Host 'Check finished, nothing was built.'; exit 0 }
Write-Host ''
Write-Host 'Done. The folder for-vita has everything for the Vita, COPY-TO-VITA.txt explains the rest.' -ForegroundColor Green
