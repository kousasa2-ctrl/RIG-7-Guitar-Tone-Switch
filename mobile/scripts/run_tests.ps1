# Rig-phone — запуск интеграционных тестов (unittest).
$scriptDir = Split-Path -Parent $PSCommandPath
$src = Join-Path (Join-Path $scriptDir "..") "src"

Set-Location $src
Write-Output "Running Rig-phone tests..."
python -m unittest discover -s tests -v
