@echo off
setlocal
cd /d "%~dp0"
if not exist vendor\scripthookv\lib\ScriptHookV.lib (
  echo Run powershell -File setup-deps.ps1 first.
  exit /b 1
)
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
if not exist build mkdir build
cl /nologo /std:c++17 /EHsc /MD /O2 /W3 /LD /utf-8 /Ivendor\scripthookv\inc /Ivendor\json src\main.cpp /Fobuild\ /link /OUT:build\GameBuddyStory.asi vendor\scripthookv\lib\ScriptHookV.lib winhttp.lib user32.lib
exit /b %errorlevel%
