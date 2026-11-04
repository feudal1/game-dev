param([Parameter(Mandatory=$true)][string]$GameDir)
$ErrorActionPreference = 'Stop'
$gameRoot = (Resolve-Path -LiteralPath $GameDir).Path
if (-not (Test-Path -LiteralPath (Join-Path $gameRoot 'GTA5.exe'))) { throw 'Select the GTA5 Legacy directory containing GTA5.exe' }
if (-not (Test-Path -LiteralPath (Join-Path $gameRoot 'ScriptHookV.dll'))) { throw 'Install matching ScriptHookV first' }
$activeGame = Get-Process -Name GTA5 -ErrorAction SilentlyContinue
if ($activeGame) { throw 'Exit GTA5 before replacing the ASI' }
$source = Join-Path $PSScriptRoot 'build\GameBuddyStory.asi'
if (-not (Test-Path -LiteralPath $source)) { throw 'Run build.cmd first' }
$destination = Join-Path $gameRoot 'GameBuddyStory.asi'
if (Test-Path -LiteralPath $destination) {
    Copy-Item -LiteralPath $destination -Destination "$destination.$(Get-Date -Format yyyyMMdd-HHmmss).bak"
}
Copy-Item -LiteralPath $source -Destination $destination -Force
if ((Get-FileHash $source).Hash -ne (Get-FileHash $destination).Hash) { throw 'Installed file hash mismatch' }
Write-Host "Installed and verified $destination"
