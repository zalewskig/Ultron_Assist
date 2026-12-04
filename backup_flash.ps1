<#
.SYNOPSIS
    Wykonuje pelna kopie zapasowa 4 MB pamieci Flash ESP32-C3 przed testami/flashowaniem.
#>

param(
    [string]$Port = "COM3",
    [string]$Name = ""
)

$backupDir = Join-Path $PSScriptRoot "backups"
if (-not (Test-Path $backupDir)) {
    New-Item -ItemType Directory -Force -Path $backupDir | Out-Null
}

if (-not $Name) {
    $stamp = Get-Date -Format "yyyyMMdd_HHmmss"
    $Name = "esp32c3_backup_${Port}_${stamp}.bin"
}
$outFile = Join-Path $backupDir $Name

# Szukaj esptool.exe w pakietach Arduino15
$esptool = Get-ChildItem -Path "$env:LOCALAPPDATA\Arduino15\packages\esp32\tools\esptool_py" -Filter "esptool.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName

if (-not $esptool) {
    if (Get-Command "esptool" -ErrorAction SilentlyContinue) {
        $esptool = "esptool"
    } elseif (Get-Command "esptool.py" -ErrorAction SilentlyContinue) {
        $esptool = "esptool.py"
    } else {
        Write-Error "Nie znaleziono esptool.exe ani esptool.py!"
        exit 1
    }
}

Write-Host "=== Kopia zapasowa Flash ESP32-C3 (4 MB) ===" -ForegroundColor Cyan
Write-Host "Narzedzie: $esptool"
Write-Host "Port:      $Port"
Write-Host "Plik:      $outFile"

& $esptool --chip esp32c3 --port $Port --baud 460800 read_flash 0x0 0x400000 $outFile

if ($LASTEXITCODE -eq 0 -and (Test-Path $outFile)) {
    $sizeMB = [math]::Round((Get-Item $outFile).Length / 1MB, 2)
    Write-Host "[SUKCES] Zapisano kopie ($sizeMB MB): $outFile" -ForegroundColor Green
} else {
    Write-Host "[BLAD] Nie udalo sie odczytac pamieci Flash (kod: $LASTEXITCODE)" -ForegroundColor Red
    exit 1
}
