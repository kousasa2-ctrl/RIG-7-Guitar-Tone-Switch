# Rig-phone — запуск Android-приложения (Flet).
$scriptDir = Split-Path -Parent $PSCommandPath
$src = Join-Path (Join-Path $scriptDir "..") "src"

$ErrorActionPreference = 'Stop'
Set-Location $src

Write-Output "Launching Rig-phone from: $src"
python -m rig_phone.main

Write-Output "Exit code: $LASTEXITCODE"
