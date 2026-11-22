# Build AICommander.sga from src\ and deploy to the local mods folder.
# Usage:  powershell -File build.ps1            (build + deploy)
#         powershell -File build.ps1 -NoDeploy  (build only)
param(
    [switch]$NoDeploy
)

$ErrorActionPreference = 'Stop'
$here      = Split-Path -Parent $MyInvocation.MyCommand.Path
$coh2Root  = 'G:\SteamLibrary\steamapps\common\Company of Heroes 2'
$archive   = Join-Path $coh2Root 'Archive.exe'
$src       = Join-Path $here 'src'
$buildfile = Join-Path $here 'ai_commander.txt'
$out       = Join-Path $here 'AICommander.sga'

& $archive -a $out -c $buildfile -r $src -v
if ($LASTEXITCODE -ne 0) { throw "Archive.exe failed: $LASTEXITCODE" }
Write-Host "Built $out"

if (-not $NoDeploy) {
    $dest = Join-Path $env:USERPROFILE 'Documents\My Games\Company of Heroes 2\mods\gamemode'
    New-Item -ItemType Directory -Force $dest | Out-Null
    Copy-Item $out (Join-Path $dest 'AICommander.sga') -Force
    Write-Host "Deployed to $dest\AICommander.sga"
}
