[CmdletBinding()]
param(
    [switch]$InstallBuildTools
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Desktop = Join-Path $Root 'desktop'

if ($env:OS -ne 'Windows_NT') {
    throw 'The Darwin Manager desktop build currently targets Windows 10/11.'
}

function Refresh-UserPath {
    $cargoBin = Join-Path $env:USERPROFILE '.cargo\bin'
    if (Test-Path $cargoBin) { $env:Path = "$cargoBin;$env:Path" }
}

Refresh-UserPath
$cargo = Get-Command cargo.exe -ErrorAction SilentlyContinue
if (-not $cargo) {
    $winget = Get-Command winget.exe -ErrorAction SilentlyContinue
    if (-not $winget) {
        throw 'Rust/Cargo is missing and winget is unavailable. Install Rustup from https://rustup.rs/, reopen PowerShell, and rerun Build-Darwin.ps1.'
    }
    Write-Host 'Installing the Rust toolchain (Rustup) with winget...' -ForegroundColor Cyan
    & winget.exe install --id Rustlang.Rustup --exact --accept-source-agreements --accept-package-agreements
    if ($LASTEXITCODE -ne 0) { throw "Rustup installation failed (winget exit $LASTEXITCODE). Install from https://rustup.rs/ and retry." }
    Refresh-UserPath
    $cargo = Get-Command cargo.exe -ErrorAction SilentlyContinue
    if (-not $cargo) { throw 'Rustup was installed, but cargo.exe is not on PATH yet. Close PowerShell, reopen it, and rerun this script.' }
}

# Rust's MSVC target needs the Visual C++ linker and Windows SDK.
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = $null
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (-not $vsPath) {
    if (-not $InstallBuildTools) {
        Write-Host 'Visual Studio C++ Build Tools are required for the Windows MSVC Rust target.' -ForegroundColor Yellow
        Write-Host 'Rerun with -InstallBuildTools to install the Visual Studio 2022 C++ workload using winget.' -ForegroundColor Yellow
        throw 'Missing Visual Studio Build Tools (Desktop development with C++).'
    }
    $winget = Get-Command winget.exe -ErrorAction SilentlyContinue
    if (-not $winget) { throw 'winget is required to install Visual Studio Build Tools automatically.' }
    & winget.exe install --id Microsoft.VisualStudio.2022.BuildTools --exact --accept-source-agreements --accept-package-agreements --override '--wait --quiet --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
    if ($LASTEXITCODE -ne 0) { throw "Visual Studio Build Tools install failed (winget exit $LASTEXITCODE)." }
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
    if (-not $vsPath) { throw 'Build Tools installation may require a restart. Restart Windows and rerun Build-Darwin.ps1.' }
}

$vsDevCmd = Join-Path $vsPath 'Common7\Tools\VsDevCmd.bat'
if (-not (Test-Path $vsDevCmd)) { throw "Visual Studio developer environment script not found: $vsDevCmd" }
$manifest = Join-Path $Desktop 'Cargo.toml'
if (-not (Test-Path $manifest)) { throw "Darwin Cargo manifest not found: $manifest" }

Write-Host 'Building Darwin for Windows x64. Cargo will fetch the Rust crate dependencies automatically.' -ForegroundColor Cyan
$cmd = '"{0}" -no_logo -arch=x64 -host_arch=x64 >nul && cargo build --release --manifest-path "{1}"' -f $vsDevCmd, $manifest
& cmd.exe /d /s /c $cmd
if ($LASTEXITCODE -ne 0) { throw "Cargo build failed (exit code $LASTEXITCODE). Scroll up for the compiler output." }

$exe = Join-Path $Desktop 'target\release\darwin.exe'
if (-not (Test-Path $exe)) { throw "Build returned success but executable was not found: $exe" }
$portableExe = Join-Path $Root 'Darwin.exe'
Copy-Item -LiteralPath $exe -Destination $portableExe -Force
Write-Host ''
Write-Host "Darwin built successfully: $portableExe" -ForegroundColor Green
Write-Host 'Launch it with: .\Run-Darwin.ps1 (or double-click Darwin.exe).' -ForegroundColor Green
