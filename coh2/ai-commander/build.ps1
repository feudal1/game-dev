# Build AICommander.sga (gamemode) + AICommanderTuning.sga (tuning pack)
# and deploy both under Documents\My Games\Company of Heroes 2\mods\.
#
# Gamemode packs only permit scar files inside scar\winconditions\, so
# the wincondition scar is generated with aic_lib.scar inlined at the
# --[[AIC_LIB_INLINE]] marker. The tuning pack keeps the lib separate.
#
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
$gen       = Join-Path $here '.gen'

# --- generate .gen tree: src copy + inlined lib -------------------------
if (Test-Path $gen) { Remove-Item $gen -Recurse -Force }
Copy-Item $src $gen -Recurse

$lib   = Join-Path $gen 'scar\aic_lib.scar'
$scar  = Join-Path $gen 'scar\winconditions\ai_commander.scar'
$libText  = Get-Content $lib -Raw
$scarText = Get-Content $scar -Raw
$scarText = $scarText.Replace('--[[AIC_LIB_INLINE]]', $libText)
Set-Content -Encoding UTF8 -Path $scar -Value $scarText
# drop pack-internal helpers that are not needed in the gamemode archive
Remove-Item $lib -Force
Remove-Item (Join-Path $gen 'scar\scarutil.scar') -Force

# wincondition pack -> Documents\...\mods\gamemode
# (tuning/scenario packs were tested live: their whitelists do not
# permit .scar files, so scar injection is gamemode-only)
$out1 = Join-Path $here 'AICommander.sga'
& $archive -a $out1 -c (Join-Path $here 'ai_commander.txt') -r $gen -v
if ($LASTEXITCODE -ne 0) { throw "Archive.exe failed: $LASTEXITCODE" }
Write-Host "Built $out1"

if (-not $NoDeploy) {
    $mods = Join-Path $env:USERPROFILE 'Documents\My Games\Company of Heroes 2\mods'

    $dest1 = Join-Path $mods 'gamemode'
    New-Item -ItemType Directory -Force $dest1 | Out-Null
    Copy-Item $out1 (Join-Path $dest1 'AICommander.sga') -Force
    Write-Host "Deployed to $dest1\AICommander.sga"

    # warnings.ini enables warnings.log so coh2_bridge.py can read the
    # [AIC] battle events the mod prints. Do not clobber an existing file.
    $warnIni = Join-Path $env:USERPROFILE 'Documents\My Games\Company of Heroes 2\warnings.ini'
    if (-not (Test-Path $warnIni)) {
        "[common]`nlogfile=warnings.log" | Set-Content -Encoding ASCII $warnIni
        Write-Host "Created $warnIni"
    }
}
