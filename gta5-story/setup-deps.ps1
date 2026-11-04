$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
New-Item -ItemType Directory -Path vendor\scripthookv,vendor\json -Force | Out-Null
$sdkZip = Join-Path $PSScriptRoot 'vendor\scripthookv-sdk.zip'
Invoke-WebRequest 'https://dev-c.com/files/ScriptHookV_SDK_1.0.617.1a.zip' -Headers @{ Referer='http://www.dev-c.com/gtav/scripthookv/' } -OutFile $sdkZip
if ((Get-FileHash $sdkZip -Algorithm SHA256).Hash -ne '56B6AD265B2B93AA4E73F79F97949D72F3683A35576B977E63DDE91C6485FE22') { throw 'SDK download hash mismatch (possibly an HTML error page)' }
Expand-Archive -LiteralPath $sdkZip -DestinationPath vendor\scripthookv -Force
Invoke-WebRequest 'https://raw.githubusercontent.com/nlohmann/json/v3.11.3/single_include/nlohmann/json.hpp' -OutFile vendor\json\json.hpp
if ((Get-FileHash vendor\json\json.hpp -Algorithm SHA256).Hash -ne '9BEA4C8066EF4A1C206B2BE5A36302F8926F7FDC6087AF5D20B417D0CF103EA6') { throw 'JSON header download hash mismatch' }
Write-Host 'Dependencies ready. SDK/header are ignored by Git; license notices remain in downloads.'
