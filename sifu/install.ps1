param(
    [Parameter(Mandatory=$true)][string]$GameDir,
    [switch]$InstallUE4SS
)
$ErrorActionPreference = 'Stop'
$gameRoot = (Resolve-Path -LiteralPath $GameDir).Path
$binDir = Join-Path $gameRoot 'Sifu\Binaries\Win64'
if (-not (Test-Path -LiteralPath (Join-Path $binDir 'Sifu-Win64-Shipping.exe'))) {
    throw 'Select the Sifu root directory (contains Sifu\Binaries\Win64\Sifu-Win64-Shipping.exe)'
}
$activeGame = Get-Process -Name 'Sifu-Win64-Shipping' -ErrorAction SilentlyContinue
if ($activeGame) { throw 'Exit Sifu before installing files' }

if ($InstallUE4SS) {
    $ue4ss = Join-Path $PSScriptRoot 'vendor\ue4ss'
    if (-not (Test-Path -LiteralPath (Join-Path $ue4ss 'dwmapi.dll'))) {
        throw 'Run setup-deps.ps1 first'
    }
    # v3.0.1 stable layout: everything sits next to the exe. Do not clobber an
    # existing UE4SS-settings.ini (may contain user tweaks).
    foreach ($item in Get-ChildItem -LiteralPath $ue4ss -Force) {
        $dest = Join-Path $binDir $item.Name
        if ($item.Name -eq 'UE4SS-settings.ini' -and (Test-Path -LiteralPath $dest)) { continue }
        if ($item.Name -eq 'Mods') { continue } # merged below
        Copy-Item -LiteralPath $item.FullName -Destination $dest -Recurse -Force
    }
    Copy-Item -LiteralPath (Join-Path $ue4ss 'Mods') -Destination (Join-Path $binDir 'Mods') -Recurse -Force
    Write-Host "UE4SS installed into $binDir (delete dwmapi.dll to uninstall)"
} elseif (-not (Test-Path -LiteralPath (Join-Path $binDir 'dwmapi.dll'))) {
    throw 'UE4SS not found next to the exe; rerun with -InstallUE4SS'
}

$modDest = Join-Path $binDir 'Mods\GameBuddySifu\scripts'
New-Item -ItemType Directory -Path $modDest -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'mod\GameBuddySifu\scripts\main.lua') -Destination (Join-Path $modDest 'main.lua') -Force

$modsTxt = Join-Path $binDir 'Mods\mods.txt'
$entry = 'GameBuddySifu : 1'
if (Test-Path -LiteralPath $modsTxt) {
    $lines = Get-Content -LiteralPath $modsTxt
    if ($lines -notmatch '^\s*GameBuddySifu\s*:') { Add-Content -LiteralPath $modsTxt -Value $entry }
    else { ($lines -replace '^\s*GameBuddySifu\s*:.*', $entry) | Set-Content -LiteralPath $modsTxt }
} else {
    Set-Content -LiteralPath $modsTxt -Value $entry
}
Write-Host "Installed GameBuddySifu mod -> $modDest"
Write-Host 'In-game: F9 dump pawn classes, F10 spawn/recall companion, F11 despawn.'
Write-Host 'Bridge: python bridge\sifu_bridge.py   (run while playing)'
