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
$Installer = Join-Path $PSScriptRoot 'launcher\Install-Darwin.ps1'
if (-not (Test-Path -LiteralPath $Installer)) {
    throw "Darwin installer is missing: $Installer. Extract the complete Darwin source ZIP first."
}
$Arguments = @('-Drive', $Drive, '-RepoRoot', $RepoRoot)
if ($Firmware) { $Arguments += @('-Firmware', $Firmware) }
if ($AppOnly) { $Arguments += '-AppOnly' }
& $Installer @Arguments
if ($LASTEXITCODE -and $LASTEXITCODE -ne 0) {
    throw "Darwin installer failed with exit code $LASTEXITCODE."
}
