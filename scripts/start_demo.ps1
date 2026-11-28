param(
  [string]$Python = 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

function Read-RequiredSecret([string]$Name, [string]$Prompt) {
  if ([Environment]::GetEnvironmentVariable($Name)) { return }
  $secure = Read-Host -AsSecureString $Prompt
  $ptr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
  try {
    [Environment]::SetEnvironmentVariable($Name, [Runtime.InteropServices.Marshal]::PtrToStringBSTR($ptr), 'Process')
  } finally {
    [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($ptr)
  }
}

Read-RequiredSecret 'FG_ROOT_PASSWORD' 'Set the local root password'
Read-RequiredSecret 'FG_OPERATOR_PASSWORD' 'Set the local operator password'
if (-not $env:FG_SIMULATOR_TOKEN) {
  $env:FG_SIMULATOR_TOKEN = [guid]::NewGuid().ToString('N')
}

$simulator = Start-Process -FilePath $Python -ArgumentList @('simulators/rtsp_source.py', '--channels', '4', '--duration', '8100') -WorkingDirectory $root -WindowStyle Hidden -PassThru
try {
  Start-Sleep -Seconds 2
  & $Python 'python/launcher.py'
} finally {
  if (-not $simulator.HasExited) { Stop-Process -Id $simulator.Id -Force }
}
