$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Candidates = @(
    (Join-Path $Root 'Darwin.exe'),
    (Join-Path $Root 'desktop\target\release\darwin.exe')
)
$Exe = $Candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if (-not $Exe) {
    throw 'Darwin has not been built yet. Run .\Build-Darwin.ps1 or download the portable Darwin Windows release.'
}
Start-Process -FilePath $Exe -WorkingDirectory $Root
