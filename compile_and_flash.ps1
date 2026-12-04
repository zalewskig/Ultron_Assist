<#
.SYNOPSIS
    Kompiluje i opcjonalnie wgrywa firmware Ultron na GZEEK Xmini-C3 (ESP32-C3).
    UWAGA: Port COM musi zostac podany jawnie przez -Port, aby przypadkiem nie nadpisac innej podlaczonej plytki ESP32!
#>

param(
    [string]$Port = "",
    [switch]$CompileOnly,
    [string]$SketchDir = ""
)

if (-not $SketchDir) {
    $SketchDir = Join-Path $PSScriptRoot "firmware\ultron"
}

if (-not $CompileOnly -and -not $Port) {
    Write-Host "[OCHRONA] Nie podano parametru -Port!" -ForegroundColor Red
    Write-Host "Aby przypadkiem nie nadpisac innej podlaczonej plytki ESP32, podaj port docelowej plytki jawnie:" -ForegroundColor Yellow
    Write-Host "  .\compile_and_flash.ps1 -Port COM5" -ForegroundColor Cyan
    Write-Host "Lub uzyj -CompileOnly, aby tylko skompilowac." -ForegroundColor Cyan
    exit 1
}

$cliPath = "C:\Program Files\Arduino CLI\arduino-cli.exe"
if (-not (Test-Path $cliPath)) {
    if (Get-Command "arduino-cli" -ErrorAction SilentlyContinue) {
        $cliPath = "arduino-cli"
    } else {
        Write-Error "Nie znaleziono arduino-cli!"
        exit 1
    }
}

$FQBN = "esp32:esp32:esp32c3:CDCOnBoot=cdc,FlashFreq=40,FlashMode=dio,FlashSize=4M,PartitionScheme=min_spiffs"

Write-Host "=== Kompilacja ULTRON dla ESP32-C3 ===" -ForegroundColor Cyan
Write-Host "Szkic: $SketchDir"
Write-Host "FQBN:  $FQBN"

& $cliPath compile --fqbn $FQBN $SketchDir
if ($LASTEXITCODE -ne 0) {
    Write-Host "[BLAD] Kompilacja zakonczona bledem (kod: $LASTEXITCODE)" -ForegroundColor Red
    exit $LASTEXITCODE
}

Write-Host "[SUKCES] Kompilacja zakonczona pomyslnie!" -ForegroundColor Green

if ($CompileOnly) {
    exit 0
}

Write-Host "`nWgrywanie firmware ULTRON na $Port..." -ForegroundColor Yellow
& $cliPath upload -p $Port --fqbn $FQBN $SketchDir
if ($LASTEXITCODE -eq 0) {
    Write-Host "[SUKCES] Firmware ULTRON wgrany na $Port!" -ForegroundColor Green
    Write-Host "1. Polacz sie z AP: Ultron-Setup (192.168.4.1), jesli brak Wi-Fi" -ForegroundColor Cyan
    Write-Host "2. Przetestuj mikrofon: 3x klik BOOT (Echo) lub 'mic' w Monitorze Serial" -ForegroundColor Cyan
} else {
    Write-Host "[BLAD] Wgrywanie nie powiodlo sie (kod: $LASTEXITCODE)." -ForegroundColor Red
}
