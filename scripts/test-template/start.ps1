$root = $PSScriptRoot
$exe = Join-Path $root 'factoryguard.exe'
$logs = Join-Path $root 'logs'
$sim = Start-Process -FilePath $exe -ArgumentList '--simulator' -WorkingDirectory $root -WindowStyle Hidden -RedirectStandardOutput (Join-Path $logs 'simulator.out.log') -RedirectStandardError (Join-Path $logs 'simulator.err.log') -PassThru
Start-Sleep -Seconds 3
$app = Start-Process -FilePath $exe -WorkingDirectory $root -WindowStyle Hidden -RedirectStandardOutput (Join-Path $logs 'launcher.out.log') -RedirectStandardError (Join-Path $logs 'launcher.err.log') -PassThru
@{launcherPid=$app.Id; simulatorPid=$sim.Id; startedAt=(Get-Date).ToString('o')} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $logs 'test-processes.json') -Encoding utf8
$ready=$false
for($i=0;$i -lt 60;$i++){
  Start-Sleep -Milliseconds 500
  try {
    $health=Invoke-RestMethod 'http://127.0.0.1:9995/health' -TimeoutSec 2
    if($health.status -eq 'READY'){$ready=$true;break}
  } catch {}
}
if(-not $ready){
  Get-Content (Join-Path $logs 'launcher.err.log') -Tail 80 -ErrorAction SilentlyContinue
  throw 'FactoryGuard test package did not become ready'
}
'FactoryGuard test package ready: http://127.0.0.1:9995'
