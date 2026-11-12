param(
    [switch]$Deploy,
    [string]$GameDir = "G:\Sifu\Sifu\Binaries\Win64",
    [string]$ToolchainBin = ""
)
$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot
$OutDir = Join-Path $Root "build"
New-Item -ItemType Directory -Force $OutDir | Out-Null

if ($ToolchainBin) { $env:Path = $ToolchainBin + ";" + $env:Path }
if (-not (Get-Command g++ -ErrorAction SilentlyContinue)) {
    throw "g++ not found. Pass WinLibs bin with -ToolchainBin `"C:\winlibs\mingw64\bin`"."
}

$sources = @(
    "src\dllmain.cpp"
    "src\core\log.cpp"
    "src\core\hooks.cpp"
    "src\ue\reflection.cpp"
    "src\game\actors.cpp"
    "src\game\companion.cpp"
    "src\game\fight.cpp"
    "src\bridge\bridge.cpp"
    "src\proxy\dsound_proxy.cpp"
) | ForEach-Object { Join-Path $Root $_ }

# MinHook is C89 -- compile with gcc into objects, then link them into the DLL.
$mhRoot = Join-Path $Root "third_party\minhook"
$mhObjs = @()
foreach ($c in @("src\buffer.c", "src\hook.c", "src\trampoline.c", "src\hde\hde64.c")) {
    $src = Join-Path $mhRoot $c
    $obj = Join-Path $OutDir ((Split-Path $c -Leaf) + ".o")
    & gcc -O2 -I"$mhRoot\include" -I"$mhRoot\src" -c $src -o $obj
    if ($LASTEXITCODE -ne 0) { throw "minhook compile failed: $c" }
    $mhObjs += "`"$obj`""
}

$dll = Join-Path $OutDir "dsound.dll"
$defFile = Join-Path $Root "src\proxy\dsound.def"
$logFile = Join-Path $OutDir "build.log"
$flags = "-O2 -std=c++17 -static -static-libgcc -static-libstdc++ -Wall -Wextra -s -lkernel32 -luser32"
$srcArgs = (($sources | ForEach-Object { "`"$_`"" }) + $mhObjs) -join " "

cmd /c "g++ -shared -o `"$dll`" $srcArgs `"$defFile`" $flags > `"$logFile`" 2>&1"
if ($LASTEXITCODE -ne 0) {
    Get-Content $logFile | ForEach-Object { Write-Host $_ }
    throw "compile failed (see $logFile)"
}
Get-Content $logFile | ForEach-Object { Write-Host $_ }
$size = [math]::Round((Get-Item $dll).Length / 1KB, 1)
Write-Host "built $dll ($size KB)" -ForegroundColor Green

if ($Deploy) {
    Copy-Item $dll (Join-Path $GameDir "dsound.dll") -Force
    Write-Host "deployed to $GameDir" -ForegroundColor Green
}
