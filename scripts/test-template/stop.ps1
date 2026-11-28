$root = $PSScriptRoot
$statePath = Join-Path $root 'logs/test-processes.json'
if(Test-Path -LiteralPath $statePath){
  $state=Get-Content -Raw -LiteralPath $statePath | ConvertFrom-Json
  Stop-Process -Id $state.launcherPid -Force -ErrorAction SilentlyContinue
  Stop-Process -Id $state.simulatorPid -Force -ErrorAction SilentlyContinue
}
Get-Process -Name mediamtx,ffmpeg -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
'FactoryGuard test package stopped'
