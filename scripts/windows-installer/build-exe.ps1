# Build the one-file installer (runs on any 64-bit Windows 10/11 PC).
#   powershell -ExecutionPolicy Bypass -File scripts\windows-installer\build-exe.ps1 [-Channel Darwin|Cosmo] [-Version 3.5]
# Darwin = stable (dist\Darwin-Installer.exe), Cosmo = nightly (dist\Darwin-Cosmo-Installer.exe).
# Needs Python 3.12 (py launcher) and the payload in dist\payload (apps, library,
# wallpapers, firmware, data), assembled from a NanoApps build of this project.
param(
    [ValidateSet('Darwin', 'Cosmo')][string]$Channel = 'Darwin',
    [string]$Version = '3.5'
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$darwin = Resolve-Path (Join-Path $here '..\..')
$payload = Join-Path $darwin 'dist\payload'
$nano = Join-Path $darwin '..\..\NanoApps'
if (-not (Test-Path $payload)) { throw "payload missing: $payload" }
$name = if ($Channel -eq 'Darwin') { 'Darwin-Installer' } else { 'Darwin-Cosmo-Installer' }
$sha = (git -C $darwin rev-parse --short HEAD) 2>$null
$build = (Get-Date -Format 'yyyy.MM.dd') + $(if ($sha) { "-$sha" } else { '' })
py -3.12 -m pip install --quiet --upgrade pyinstaller
$work = Join-Path $env:TEMP 'darwin-installer-build'
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Join-Path $work 'tools'), (Join-Path $work 'sdk') | Out-Null
Copy-Item (Join-Path $here 'darwin_installer.py') $work
Copy-Item (Join-Path $here 'nanoapps_setup.py') $work
"CHANNEL = '$Channel'`nVERSION = '$Version'`nBUILD = '$build'`n" | Set-Content -Encoding ascii (Join-Path $work 'build_info.py')
# NanoApps' installer and the modules it imports; runtime_compat reads ../sdk
foreach ($t in 'app_install.py', 'package_app.py', 'wrap_resident_slot.py', 'runtime_compat.py') {
    Copy-Item (Join-Path $nano "tools\$t") (Join-Path $work 'tools')
}
Copy-Item (Join-Path $nano 'sdk\hb_runtime_compat.h') (Join-Path $work 'sdk')
Push-Location $work
py -3.12 -m PyInstaller --onefile --console --name $name `
    --add-data "$payload;payload" --add-data "tools;tools" --add-data "sdk;sdk" `
    --paths tools --hidden-import app_install --hidden-import package_app `
    --hidden-import wrap_resident_slot --hidden-import runtime_compat --hidden-import nanoapps_setup `
    --hidden-import build_info `
    darwin_installer.py
Pop-Location
$out = Join-Path $darwin "dist\$name.exe"
Copy-Item (Join-Path $work "dist\$name.exe") $out -Force
Write-Host "Built: $out ($Channel $Version, build $build)"
