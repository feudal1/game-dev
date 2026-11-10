$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
New-Item -ItemType Directory -Path vendor -Force | Out-Null
$zip = Join-Path $PSScriptRoot 'vendor\zDEV-UE4SS_v3.0.1.zip'
Invoke-WebRequest 'https://github.com/UE4SS-RE/RE-UE4SS/releases/download/v3.0.1/zDEV-UE4SS_v3.0.1.zip' -OutFile $zip
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne 'AF777D2AF33FCE4D520DE35A8665E417376BCC530FEC647778012CE6CDF51B2B') {
    throw 'UE4SS dev package hash mismatch (possibly a changed re-release)'
}
Expand-Archive -LiteralPath $zip -DestinationPath vendor\ue4ss -Force
Write-Host 'UE4SS v3.0.1 dev package ready in vendor\ue4ss (ignored by Git).'
Write-Host 'Runtime install: install.ps1 -GameDir <Sifu root> -InstallUE4SS'
