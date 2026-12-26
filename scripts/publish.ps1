# Publish an installer build to a GitHub release channel.
#   powershell -File scripts\publish.ps1 -Channel Cosmo                 # nightly: replaces the rolling "cosmo" pre-release
#   powershell -File scripts\publish.ps1 -Channel Darwin -Version 3.6   # stable: new v3.6 release
# Cosmo builds from the cosmo branch; Darwin builds from main. The working tree must be clean and pushed.
param(
    [Parameter(Mandatory)][ValidateSet('Darwin', 'Cosmo')][string]$Channel,
    [string]$Version = '3.5'
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..')
Push-Location $root
try {
    $branch = git rev-parse --abbrev-ref HEAD
    $want = if ($Channel -eq 'Cosmo') { 'cosmo' } else { 'main' }
    if ($branch -ne $want) { throw "$Channel publishes from '$want'; you are on '$branch'." }
    if (git status --porcelain) { throw 'Commit your changes first.' }
    git push -q origin $want
    & (Join-Path $root 'scripts\windows-installer\build-exe.ps1') -Channel $Channel -Version $Version
    $sha = git rev-parse --short HEAD
    if ($Channel -eq 'Cosmo') {
        $exe = 'dist\Darwin-Cosmo-Installer.exe'
        $date = Get-Date -Format 'yyyy-MM-dd'
        # PowerShell 5.1 turns native stderr into errors under 'Stop'; these may legitimately warn
        $ErrorActionPreference = 'Continue'
        gh release delete cosmo --yes --cleanup-tag 2>&1 | Out-Null   # no release yet is fine
        git tag -f cosmo 2>&1 | Out-Null
        git push -q -f origin cosmo 2>&1 | Out-Null
        $ErrorActionPreference = 'Stop'
        gh release create cosmo $exe --prerelease --target cosmo --title "Cosmo (nightly) $date" `
            --notes "Nightly test build of Darwin from the cosmo branch ($sha, $date). Newest features; may break. For everyday use, install the latest Darwin release."
    } else {
        $exe = 'dist\Darwin-Installer.exe'
        gh release create "v$Version" $exe --target main --title "Darwin $Version" --generate-notes --latest
    }
    Write-Host "Published $Channel ($sha)."
} finally { Pop-Location }
