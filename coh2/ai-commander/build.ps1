# Build AICommander.sga (gamemode) + AICommanderTuning.sga (tuning pack)
# and deploy both to the local CoH2 folders.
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

# 1) wincondition pack -> Documents\My Games\...\mods\gamemode
$out1 = Join-Path $here 'AICommander.sga'
& $archive -a $out1 -c (Join-Path $here 'ai_commander.txt') -r $src -v
if ($LASTEXITCODE -ne 0) { throw "Archive.exe failed: $LASTEXITCODE" }
Write-Host "Built $out1"

# 2) global tuning pack -> <game>\mods\tuning  (loads in every mode,
#    including campaign missions: it carries the scarutil.scar override)
$out2 = Join-Path $here 'AICommanderTuning.sga'
& $archive -a $out2 -c (Join-Path $here 'ai_commander_tuning.txt') -r $src -v
if ($LASTEXITCODE -ne 0) { throw "Archive.exe failed: $LASTEXITCODE" }
Write-Host "Built $out2"

if (-not $NoDeploy) {
    $dest1 = Join-Path $env:USERPROFILE 'Documents\My Games\Company of Heroes 2\mods\gamemode'
    New-Item -ItemType Directory -Force $dest1 | Out-Null
    Copy-Item $out1 (Join-Path $dest1 'AICommander.sga') -Force
    Write-Host "Deployed to $dest1\AICommander.sga"

    $dest2 = Join-Path $coh2Root 'mods\tuning'
    New-Item -ItemType Directory -Force $dest2 | Out-Null
    Copy-Item $out2 (Join-Path $dest2 'AICommanderTuning.sga') -Force
    Write-Host "Deployed to $dest2\AICommanderTuning.sga"

    # warnings.ini enables warnings.log so coh2_bridge.py can read the
    # [AIC] battle events the mod prints. Do not clobber an existing file.
    $warnIni = Join-Path $env:USERPROFILE 'Documents\My Games\Company of Heroes 2\warnings.ini'
    if (-not (Test-Path $warnIni)) {
        "[common]`nlogfile=warnings.log" | Set-Content -Encoding ASCII $warnIni
        Write-Host "Created $warnIni"
    }
}
