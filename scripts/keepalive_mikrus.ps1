<#
.SYNOPSIS
    Keepalive dla VPS (np. Mikr.us FROG) - podtrzymuje aktywnosc konta i sprawdza usluge ultron-server.
.EXAMPLE
    .\scripts\keepalive_mikrus.ps1 -SshUser "your-user" -SshHost "your-host.mikr.us" -SshPort 10000 -ApiPort 20000
    .\scripts\keepalive_mikrus.ps1 -InstallTask
    .\scripts\keepalive_mikrus.ps1 -RemoveTask
#>

param(
    [string]$SshUser = "your-user",
    [string]$SshHost = "your-host.mikr.us",
    [int]$SshPort = 10000,
    [int]$ApiPort = 20000,
    [string]$KeyPath = "$env:USERPROFILE\.ssh\id_ed25519_ultron",
    [switch]$InstallTask,
    [switch]$RemoveTask
)

$TaskName = "Ultron-Mikrus-Keepalive"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$LogDir = Join-Path $RepoRoot "logs"
$LogFile = Join-Path $LogDir "keepalive_mikrus.log"

if ($RemoveTask) {
    schtasks.exe /Delete /TN $TaskName /F
    exit $LASTEXITCODE
}

if ($InstallTask) {
    $ScriptPath = $MyInvocation.MyCommand.Path
    $Action = "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$ScriptPath`" -SshUser `"$SshUser`" -SshHost `"$SshHost`" -SshPort $SshPort -ApiPort $ApiPort -KeyPath `"$KeyPath`""
    schtasks.exe /Create /TN $TaskName /TR $Action /SC DAILY /MO 14 /ST 10:00 /F
    if ($LASTEXITCODE -eq 0) {
        Write-Host "[OK] Zarejestrowano zadanie Harmonogramu Zadan '$TaskName' (co 14 dni o 10:00)." -ForegroundColor Green
    }
    exit $LASTEXITCODE
}

if (-not (Test-Path $LogDir)) {
    New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
}

if (-not (Test-Path $KeyPath)) {
    Write-Error "Brak klucza SSH: $KeyPath"
    exit 1
}

$stamp = Get-Date -Format "yyyy-MM-dd HH:mm:ss"
$out = & ssh.exe -i $KeyPath -p $SshPort -o BatchMode=yes -o ConnectTimeout=15 -o StrictHostKeyChecking=accept-new "${SshUser}@${SshHost}" "date && rc-service ultron-server status && curl -kfsS https://127.0.0.1:${ApiPort}/health" 2>&1
$exitCode = $LASTEXITCODE
$flat = (($out | Out-String) -replace "[\r\n]+", " ").Trim()

if ($exitCode -eq 0) {
    $line = "[$stamp] OK: $flat"
    Add-Content -Path $LogFile -Value $line -Encoding UTF8
    Write-Host $line -ForegroundColor Green
    exit 0
} else {
    $line = "[$stamp] ERROR ($exitCode): $flat"
    Add-Content -Path $LogFile -Value $line -Encoding UTF8
    Write-Host $line -ForegroundColor Red
    exit $exitCode
}
