[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[A-Za-z]$')]
    [string]$Drive,

    [string]$RepoRoot = "$env:USERPROFILE\Downloads\NanoApps",

    [ValidateSet('2012', '2015')]
    [string]$Firmware,

    [switch]$AppOnly
)

$ErrorActionPreference = 'Stop'
$BundleRoot = Split-Path -Parent $PSScriptRoot
$DriveRoot = $Drive.ToUpperInvariant() + ':\'
$OutputRoot = Join-Path $env:USERPROFILE 'Downloads\Darwin-Output'

function ConvertTo-WslPath([string]$Path) {
    $full = [System.IO.Path]::GetFullPath($Path)
    if ($full -notmatch '^([A-Za-z]):\\(.*)$') {
        throw "Expected a Windows drive path, received: $full"
    }
    $letter = $Matches[1].ToLowerInvariant()
    $tail = $Matches[2] -replace '\\', '/'
    return "/mnt/$letter/$tail"
}

if (-not (Test-Path -LiteralPath (Join-Path $RepoRoot 'start'))) {
    throw "NanoApps source checkout not found: $RepoRoot. Expected a folder containing 'start'."
}
if (-not (Test-Path -LiteralPath $DriveRoot)) {
    throw "Drive $DriveRoot is not mounted. Connect the iPod and confirm its drive letter."
}
$hasApps = Test-Path -LiteralPath (Join-Path $DriveRoot 'Apps') -PathType Container
$hasControl = Test-Path -LiteralPath (Join-Path $DriveRoot 'iPod_Control') -PathType Container
$hasLibrary = Test-Path -LiteralPath (Join-Path $DriveRoot 'Library') -PathType Container
$hasData = Test-Path -LiteralPath (Join-Path $DriveRoot 'Data') -PathType Container
$hasIos = Test-Path -LiteralPath (Join-Path $DriveRoot 'iOS') -PathType Container
if (-not ($hasApps -and ($hasControl -or ($hasLibrary -and $hasData -and $hasIos)))) {
    throw "Safety check failed: $DriveRoot is missing the NanoApps volume markers. Expected Apps + iPod_Control, or Apps/Data/iOS/Library."
}

if ($AppOnly) {
    $residentProof = Join-Path (Join-Path $DriveRoot 'Library') 'DarwinResident.active'
    $residentReady = $false
    if (Test-Path -LiteralPath $residentProof -PathType Leaf) {
        $residentReady = ((Get-Content -LiteralPath $residentProof -Raw -ErrorAction SilentlyContinue).Trim() -eq 'DARWIN_RESIDENT_V3')
    }
    if (-not $residentReady) {
        throw "App-only mode is unavailable: the matching resident firmware has not booted on $DriveRoot. Build the matching IPSW, install it with Apple Devices/iTunes using Shift + Check for Update (never Restore), boot once, then retry app-only."
    }
}

if (-not $AppOnly -and -not $Firmware) {
    Write-Host 'Select the firmware revision that matches this iPod. Do not guess.' -ForegroundColor Yellow
    do { $Firmware = Read-Host 'Enter 2012 or 2015' } while ($Firmware -notin @('2012', '2015'))
}
# In app-only mode Firmware remains $null. Do not assign an empty string to a ValidateSet parameter.

$wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
if (-not $wsl) { throw 'WSL is not installed. Install WSL with: wsl --install -d Ubuntu, then restart Windows.' }
$distros = & wsl.exe --list --quiet 2>$null | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ }
if (-not $distros -or $LASTEXITCODE -ne 0) {
    throw 'No WSL Linux distribution is installed. Run: wsl --install -d Ubuntu ; restart Windows; then rerun Darwin.'
}

New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null
$bashScript = Join-Path $BundleRoot 'scripts\build-darwin-wsl.sh'
$installerPy = Join-Path $BundleRoot 'scripts\install_package.py'
$patcherPy = Join-Path $BundleRoot 'launcher\scripts\apply-v2.py'
if (-not (Test-Path -LiteralPath $bashScript) -or -not (Test-Path -LiteralPath $installerPy) -or -not (Test-Path -LiteralPath $patcherPy)) {
    throw "Darwin bundle is incomplete. Expected scripts under $BundleRoot\scripts and $BundleRoot\launcher."
}

$repoLinux = ConvertTo-WslPath $RepoRoot
$bundleLinux = ConvertTo-WslPath $BundleRoot
$driveLinux = ConvertTo-WslPath $DriveRoot
$outputLinux = ConvertTo-WslPath $OutputRoot
$scriptLinux = ConvertTo-WslPath $bashScript

Write-Host "NanoApps source: $RepoRoot" -ForegroundColor Cyan
Write-Host "iPod destination: $DriveRoot" -ForegroundColor Cyan
Write-Host "Darwin mode: $(if ($AppOnly) { 'app-only' } else { "firmware $Firmware + app" })" -ForegroundColor Cyan
Write-Host 'The script will keep a backup of files it updates and will not erase other installed apps.' -ForegroundColor Yellow

$firmwareArg = if ($Firmware) { $Firmware } else { '-' }
& wsl.exe --exec bash $scriptLinux $repoLinux $bundleLinux $driveLinux $firmwareArg $outputLinux
$exitCode = $LASTEXITCODE
if ($exitCode -ne 0) {
    throw "Darwin build/install failed inside WSL (exit code $exitCode). Review the preceding output; existing unrelated apps were not intentionally removed."
}

# A full firmware build invalidates any proof left by the previous resident image.
# Clear only Darwin-owned proof files; the new resident recreates them after it boots.
if (-not $AppOnly) {
    $libraryRoot = Join-Path $DriveRoot 'Library'
    foreach ($proofName in @('DarwinResident.active', 'DarwinBoot.active')) {
        $proofPath = Join-Path $libraryRoot $proofName
        if (Test-Path -LiteralPath $proofPath -PathType Leaf) {
            Remove-Item -LiteralPath $proofPath -Force
        }
    }
}

# Do not force-enable Darwin on installation. Settings > Default Launcher is
# the sole owner of Apps/.homeboot, matching the original iOS launcher's toggle.
$appsRoot = Join-Path $DriveRoot 'Apps'

Write-Host ''
Write-Host 'DARWIN APP INSTALLED' -ForegroundColor Green
Write-Host "App folder: $appsRoot\Darwin.nanoapp (or the preserved existing folder name)" -ForegroundColor Green
Write-Host 'Default Launcher: configure in Darwin Settings > Default Launcher' -ForegroundColor Green
Write-Host "Firmware output folder: $OutputRoot" -ForegroundColor Green
if (-not $AppOnly) {
    Write-Host ''
    Write-Host 'IMPORTANT: Darwin does not flash firmware automatically.' -ForegroundColor Yellow
    Write-Host 'The matching IPSW is built and copied into Darwin-Output automatically.' -ForegroundColor Green
    Write-Host 'Install it in Apple Devices/iTunes: select iPod > Check for Update while holding SHIFT > choose the IPSW in Darwin-Output.' -ForegroundColor Yellow
    Write-Host 'Do NOT choose Restore. The script cannot flash the iPod itself; Apple Devices/iTunes performs the firmware update.' -ForegroundColor Yellow
    Write-Host 'After the firmware update, reconnect the iPod and run this same script with -AppOnly if Apps or wallpapers were removed by the update.' -ForegroundColor Yellow
} else {
    Write-Host 'App-only update complete. It does not install or rebuild resident firmware; .homeboot is only acted on by a matching flashed resident.' -ForegroundColor Yellow
}
